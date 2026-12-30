#include "bookreplay/book.hpp"
#include "bookreplay/dbn.hpp"
#include "bookreplay/fast_book.hpp"
#include "bookreplay/queue_positions.hpp"
#include "bookreplay/shadow_validation.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "book_types.hpp"
#include "fifo_stream.hpp"
#include "synthetic_stream.hpp"
#include "toy_stream.hpp"

namespace bookreplay {
namespace {

using testing::as_events;
using testing::kBaseTs;
using testing::make_book;
using testing::px;
using testing::status;
using testing::StreamBuilder;

static_assert(ShadowBook<Book>);
static_assert(ShadowBook<FastBook>);

constexpr std::uint32_t kIid = 42004177;
constexpr std::uint64_t k0 = 0;
constexpr std::uint64_t k1 = 1;

/// The classic simulator mistake: any fill behind the order fills it whole.
class WholeOnAnyReach : public QueuePositions {
 public:
  using QueuePositions::QueuePositions;

  template <typename Sink>
  void close_event(Sink&& sink) {
    QueuePositions::close_event([&sink](Reach reach, const MboMsg& trade) {
      if (reach.kind == ReachKind::kAtPrice && reach.quantity != 0) {
        reach.quantity = std::numeric_limits<std::uint64_t>::max();
      }
      sink(reach, trade);
    });
  }
};

class BlindToThrough : public QueuePositions {
 public:
  using QueuePositions::QueuePositions;

  template <typename Sink>
  void close_event(Sink&& sink) {
    QueuePositions::close_event([&sink](const Reach& reach, const MboMsg& trade) {
      if (reach.kind != ReachKind::kThrough) {
        sink(reach, trade);
      }
    });
  }
};

class SeesItsOwnOrder : public QueuePositions {
 public:
  using QueuePositions::QueuePositions;

  [[nodiscard]] Slot place(Side side, std::int64_t price, std::uint64_t stamp, std::uint64_t tag,
                           std::uint64_t) {
    return QueuePositions::place(side, price, stamp, tag, 0);
  }
};

class CountsEveryFillAhead : public QueuePositions {
 public:
  using QueuePositions::QueuePositions;

  template <typename Lookup>
  void on_fill(const MboMsg& fill, Lookup&& resting) {
    QueuePositions::on_fill(fill, [&resting] {
      std::optional<RestingView> found = resting();
      if (found) {
        found->stamp = 0;
      }
      return found;
    });
  }
};

class CountsNoFillAhead : public QueuePositions {
 public:
  using QueuePositions::QueuePositions;

  template <typename Lookup>
  void on_fill(const MboMsg& fill, Lookup&& resting) {
    QueuePositions::on_fill(fill, [&resting] {
      std::optional<RestingView> found = resting();
      if (found) {
        found->stamp = std::numeric_limits<std::uint64_t>::max();
      }
      return found;
    });
  }
};

class FindsNoOrder : public QueuePositions {
 public:
  using QueuePositions::QueuePositions;

  template <typename Lookup>
  void on_fill(const MboMsg& fill, Lookup&&) {
    QueuePositions::on_fill(fill, [] { return std::optional<RestingView>{}; });
  }
};

/// Counts an iceberg's hidden tranches as ahead of what rests behind it.
class TakesHiddenLotsForShown : public QueuePositions {
 public:
  using QueuePositions::QueuePositions;

  template <typename Lookup>
  void on_fill(const MboMsg& fill, Lookup&& resting) {
    QueuePositions::on_fill(fill, [&resting] {
      std::optional<RestingView> found = resting();
      if (found) {
        found->size = std::numeric_limits<decltype(found->size)>::max();
        found->filled = 0;
      }
      return found;
    });
  }
};

class TakesAnOrderToRestWhereItIsFilled : public QueuePositions {
 public:
  using QueuePositions::QueuePositions;

  template <typename Lookup>
  void on_fill(const MboMsg& fill, Lookup&& resting) {
    QueuePositions::on_fill(fill, [&resting, &fill] {
      std::optional<RestingView> found = resting();
      if (found) {
        found->price = fill.price;
        found->stamp = 0;
      }
      return found;
    });
  }
};

template <std::uint64_t Lots>
class SizesAThroughAt : public QueuePositions {
 public:
  using QueuePositions::QueuePositions;

  template <typename Sink>
  void close_event(Sink&& sink) {
    QueuePositions::close_event([&sink](Reach reach, const MboMsg& trade) {
      if (reach.kind == ReachKind::kThrough) {
        reach.quantity = Lots;
      }
      sink(reach, trade);
    });
  }
};

using ThroughBringsEverything = SizesAThroughAt<std::numeric_limits<std::uint64_t>::max()>;
using ThroughBringsOneLot = SizesAThroughAt<1>;

template <typename B, typename Kernel = QueuePositions>
ShadowReport shadow(const std::vector<MboMsg>& stream, std::vector<StatusMsg> statuses = {}) {
  const std::vector<MboMsg> records = as_events(stream);
  B book = make_book<B>();
  typename ShadowValidation<B, Kernel>::Options opts;
  opts.instrument_id = kIid;
  opts.trading_at_start = statuses.empty();
  ShadowValidation<B, Kernel> validation{book, statuses, opts};
  for (const MboMsg& rec : records) {
    validation.before(rec);
    book.apply(rec);
    validation.after(rec);
  }
  validation.finish();
  return validation.report();
}

template <typename B, typename Kernel = QueuePositions>
ShadowReport shadow(const StreamBuilder& s, std::vector<StatusMsg> statuses = {}) {
  return shadow<B, Kernel>(s.records(), std::move(statuses));
}

StreamBuilder three_bids() {
  StreamBuilder s;
  s.add(50, Side::kAsk, px(29001), 9).last();
  s.add(1, Side::kBid, px(29000), 5).last();
  s.add(2, Side::kBid, px(29000), 7).last();
  s.add(3, Side::kBid, px(29000), 4).last();
  return s;
}

BOOKREPLAY_BOOK_SUITE(Shadow);
BOOKREPLAY_BOOK_SUITE(ShadowWithdrawn);
BOOKREPLAY_BOOK_SUITE(ShadowRules);
BOOKREPLAY_BOOK_SUITE(ShadowFaults);
BOOKREPLAY_BOOK_SUITE(ShadowScope);

TYPED_TEST(Shadow, EachTwinPredictsWhatItsOrderWasFilledLotForLot) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 13)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(2, Side::kBid, px(29000), 7);
  s.fill(3, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).cancel(2, Side::kBid, px(29000), 7);
  s.modify(3, Side::kBid, px(29000), 3).last();

  const ShadowReport report = shadow<TypeParam>(s);
  const ShadowScore& score = report.score(ModifyRule::kBook);

  EXPECT_EQ(report.orders, std::uint64_t{4});
  EXPECT_EQ(report.twins, std::uint64_t{4});
  EXPECT_EQ(score.compared, std::uint64_t{3});
  EXPECT_EQ(score.agreed, std::uint64_t{3});
  EXPECT_EQ(report.twins_exact, std::uint64_t{3});
  EXPECT_EQ(report.twins_untested, k1);
  EXPECT_EQ(report.order_fills, std::uint64_t{3});
  EXPECT_EQ(report.order_lots, std::uint64_t{13});
  EXPECT_TRUE(report.ok());
  EXPECT_TRUE(report.reconciles());
  EXPECT_TRUE(report.finished);
}

TYPED_TEST(Shadow, APrintThatStopsShortOfAnOrderIsAnAgreementThatItGotNothing) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 5).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).last();

  const ShadowReport report = shadow<TypeParam>(s);
  const ShadowScore& score = report.score(ModifyRule::kBook);

  EXPECT_EQ(score.compared, std::uint64_t{3});
  EXPECT_EQ(score.agreed, std::uint64_t{3});
  EXPECT_TRUE(report.ok());
}

TYPED_TEST(Shadow, ATwinDoesNotCountItsOwnOrdersFillsAgainstItself) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 3).fill(1, Side::kBid, px(29000), 3);
  s.modify(1, Side::kBid, px(29000), 2).last();

  const ShadowReport blind = shadow<TypeParam>(s);
  const ShadowReport sighted = shadow<TypeParam, SeesItsOwnOrder>(s);

  EXPECT_EQ(blind.score(ModifyRule::kBook).late, k0);
  EXPECT_TRUE(blind.ok());
  EXPECT_EQ(sighted.score(ModifyRule::kBook).late, k1);
  EXPECT_EQ(sighted.score(ModifyRule::kBook).late_lots, std::uint64_t{3});
  EXPECT_EQ(sighted.count(ShadowCause::kUnexplained), k1);
  ASSERT_EQ(sighted.disagreements.size(), std::size_t{1});
  EXPECT_EQ(sighted.disagreements[0].order_id, std::uint64_t{1});
  EXPECT_EQ(sighted.disagreements[0].predicted, k0);
  EXPECT_EQ(sighted.disagreements[0].filled, std::uint64_t{3});
  EXPECT_FALSE(sighted.first_unexplained_context.empty());
  EXPECT_FALSE(sighted.ok());
  EXPECT_TRUE(sighted.reconciles());
}

TYPED_TEST(Shadow, AnIcebergsTwinIsHeldToWhatTheOrderWasShowing) {
  StreamBuilder s;
  s.add(50, Side::kAsk, px(29001), 9).last();
  s.add(1, Side::kBid, px(29000), 2).last();
  s.add(2, Side::kBid, px(29000), 4).last();
  // Order 1 shows two lots. Its third is from the next tranche, after order 2.
  s.trade(Side::kAsk, px(29000), 7)
      .fill(2, Side::kBid, px(29000), 4)
      .fill(1, Side::kBid, px(29000), 3);
  s.cancel(2, Side::kBid, px(29000), 4).modify(1, Side::kBid, px(29000), 1).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.score(ModifyRule::kBook).agreed, std::uint64_t{2});
  EXPECT_EQ(report.order_lots, std::uint64_t{6});
  EXPECT_EQ(report.order_hidden_lots, k1);
  EXPECT_TRUE(report.ok());
}

TYPED_TEST(Shadow, AnOrderThatTradesAsTheAggressorIsNotATestOfItsQueue) {
  StreamBuilder s = three_bids();
  // Order 50, the ask, is moved down into the bids.
  s.trade(Side::kAsk, px(29000), 5).aggressor(50).fill(50, Side::kAsk, px(29000), 5);
  s.fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).modify(50, Side::kAsk, px(29000), 4).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.order_aggressor_fills, k1);
  EXPECT_EQ(report.aggressor_events, k1);
  EXPECT_EQ(report.score(ModifyRule::kBook).compared, std::uint64_t{3});
  EXPECT_EQ(report.score(ModifyRule::kBook).agreed, std::uint64_t{3});
  EXPECT_TRUE(report.ok());
}

// Order 99 is not in the book, so its lots count as ahead of everyone.
TYPED_TEST(Shadow, AFillOnAnOrderTheBookDoesNotHoldIsTheNamedCauseOfWhatItLeavesEarly) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 5)
      .fill(99, Side::kBid, px(29000), 3)
      .fill(2, Side::kBid, px(29000), 2);
  s.modify(2, Side::kBid, px(29000), 5).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.score(ModifyRule::kBook).early, k1);
  EXPECT_EQ(report.score(ModifyRule::kBook).agreed, std::uint64_t{2});
  EXPECT_EQ(report.count(ShadowCause::kUnplacedFill), k1);
  EXPECT_TRUE(report.ok());
}

// The three lots nobody is named for are implied liquidity, which ranks behind
// every order at the price, so they reach all three twins.
TYPED_TEST(Shadow, APrintLargerThanItsFillsIsTheNamedCauseOfWhatItLeavesEarly) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 5).fill(2, Side::kBid, px(29000), 2);
  s.modify(2, Side::kBid, px(29000), 5).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.score(ModifyRule::kBook).early, std::uint64_t{3});
  EXPECT_EQ(report.count(ShadowCause::kUnattributed), std::uint64_t{3});
  EXPECT_TRUE(report.ok());
}

TYPED_TEST(ShadowWithdrawn, AnOrderTheVenueSkipsAndCancelsWasReached) {
  StreamBuilder s = three_bids();
  // Order 1, at the front, is skipped: the aggressor was its own firm's.
  s.trade(Side::kAsk, px(29000), 8)
      .fill(2, Side::kBid, px(29000), 7)
      .fill(3, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).cancel(2, Side::kBid, px(29000), 7);
  s.modify(3, Side::kBid, px(29000), 3).last();

  const ShadowReport report = shadow<TypeParam>(s);
  const ShadowScore& score = report.score(ModifyRule::kBook);

  EXPECT_EQ(score.compared, std::uint64_t{3});
  EXPECT_EQ(score.agreed, std::uint64_t{2});
  EXPECT_EQ(score.withdrawn, k1);
  EXPECT_EQ(score.early + score.late, k0);
  EXPECT_EQ(report.twins_withdrawn, k1);
  EXPECT_TRUE(report.ok());
  EXPECT_TRUE(report.reconciles());
}

TYPED_TEST(ShadowWithdrawn, AnOrderCancelledBehindTheLastFillIsLateForANamedReason) {
  StreamBuilder s = three_bids();
  // Order 2's cancel says the aggressor got that far; the print does not.
  s.trade(Side::kAsk, px(29000), 5).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).cancel(2, Side::kBid, px(29000), 7).last();

  const ShadowReport report = shadow<TypeParam>(s);
  const ShadowScore& score = report.score(ModifyRule::kBook);

  EXPECT_EQ(score.agreed, std::uint64_t{2});
  EXPECT_EQ(score.late, k1);
  EXPECT_EQ(report.count(ShadowCause::kWithdrawnUnreached), k1);
  EXPECT_EQ(report.twins_late, k1);
  EXPECT_TRUE(report.ok());
  EXPECT_TRUE(report.reconciles());
}

TYPED_TEST(ShadowWithdrawn, AnOrdersOwnFillIsNotQuantityThatPassedIt) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 2).fill(1, Side::kBid, px(29000), 2);
  s.cancel(1, Side::kBid, px(29000), 5).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.score(ModifyRule::kBook).late, k1);
  EXPECT_EQ(report.score(ModifyRule::kBook).late_lots, k0);
  EXPECT_EQ(report.count(ShadowCause::kWithdrawnUnreached), k1);
  EXPECT_TRUE(report.ok());
}

TYPED_TEST(ShadowWithdrawn, AnOrderCancelledAtAPriceThePrintsWentThroughWasReached) {
  StreamBuilder s;
  s.add(50, Side::kAsk, px(29001), 9).last();
  s.add(1, Side::kBid, px(29000), 5).last();
  s.add(2, Side::kBid, px(28999, 3), 6).last();
  s.trade(Side::kAsk, px(28999, 3), 2).fill(2, Side::kBid, px(28999, 3), 2);
  s.cancel(1, Side::kBid, px(29000), 5).modify(2, Side::kBid, px(28999, 3), 4).last();

  const ShadowReport report = shadow<TypeParam>(s);
  const ShadowScore& score = report.score(ModifyRule::kBook);

  EXPECT_EQ(score.compared, std::uint64_t{2});
  EXPECT_EQ(score.withdrawn, k1);
  EXPECT_EQ(score.agreed, k1);
  EXPECT_TRUE(report.ok());
}

TYPED_TEST(ShadowWithdrawn, AnOrderCancelledBelowEveryPrintIsLateToo) {
  StreamBuilder s;
  s.add(50, Side::kAsk, px(29001), 9).last();
  s.add(1, Side::kBid, px(29000), 5).last();
  s.add(2, Side::kBid, px(28999, 3), 6).last();
  s.trade(Side::kAsk, px(29000), 5).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).cancel(2, Side::kBid, px(28999, 3), 6).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.score(ModifyRule::kBook).compared, std::uint64_t{2});
  EXPECT_EQ(report.count(ShadowCause::kWithdrawnUnreached), k1);
  EXPECT_TRUE(report.ok());
}

TYPED_TEST(ShadowWithdrawn, APrintThroughAnOrderLeftRestingIsAPriorityBreach) {
  StreamBuilder s;
  s.add(50, Side::kAsk, px(29001), 9).last();
  s.add(1, Side::kBid, px(29000), 5).last();
  s.add(2, Side::kBid, px(28999, 3), 6).last();
  s.trade(Side::kAsk, px(28999, 3), 2).fill(2, Side::kBid, px(28999, 3), 2);
  s.modify(2, Side::kBid, px(28999, 3), 4).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.score(ModifyRule::kBook).early, k1);
  EXPECT_EQ(report.score(ModifyRule::kBook).early_lots, std::uint64_t{2});
  EXPECT_EQ(report.count(ShadowCause::kPriorityBreach), k1);
  EXPECT_EQ(report.twins_early, k1);
  EXPECT_TRUE(report.ok());
}

TYPED_TEST(ShadowRules, AnOrderThatGrewIsBehindAndOnlyTheRuleThatKeepsItAheadIsWrong) {
  StreamBuilder s = three_bids();
  s.modify(1, Side::kBid, px(29000), 9).last();
  // Order 2 is at the front now and takes the whole print.
  s.trade(Side::kAsk, px(29000), 4).fill(2, Side::kBid, px(29000), 4);
  s.modify(2, Side::kBid, px(29000), 3).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.modified_twins, std::uint64_t{2});
  EXPECT_EQ(report.rule_tests, k1);
  EXPECT_EQ(report.twins_rule_tested, k1);
  EXPECT_EQ(report.score(ModifyRule::kBook).early, k0);
  EXPECT_EQ(report.score(ModifyRule::kAlwaysRequeue).early, k0);
  EXPECT_EQ(report.score(ModifyRule::kNeverRequeue).early, k1);
  EXPECT_EQ(report.score(ModifyRule::kNeverRequeue).early_lots, std::uint64_t{4});
  const auto never = static_cast<std::size_t>(ModifyRule::kNeverRequeue);
  EXPECT_EQ(report.rule_differs[never], k1);
  EXPECT_EQ(report.book_held_where_differs[never], k1);
  EXPECT_EQ(report.rule_held_where_differs[never], k0);
  EXPECT_TRUE(report.ok());
}

// A twin too far back still sees its own order's fill, because the print carries
// it. Only a withdrawal can show the difference.
TYPED_TEST(ShadowRules, AnOrderThatShrankIsStillAheadAndOnlyAWithdrawalShowsIt) {
  StreamBuilder s = three_bids();
  s.modify(1, Side::kBid, px(29000), 2).last();
  s.trade(Side::kAsk, px(29000), 7).fill(2, Side::kBid, px(29000), 7);
  s.cancel(1, Side::kBid, px(29000), 2).cancel(2, Side::kBid, px(29000), 7).last();

  const ShadowReport report = shadow<TypeParam>(s);

  // Still ahead, order 1 was skipped; sent to the back, it was never reached.
  EXPECT_EQ(report.rule_tests, k1);
  EXPECT_EQ(report.score(ModifyRule::kBook).withdrawn, k1);
  EXPECT_EQ(report.score(ModifyRule::kNeverRequeue).withdrawn, k1);
  EXPECT_EQ(report.score(ModifyRule::kAlwaysRequeue).withdrawn, k0);
  EXPECT_EQ(report.score(ModifyRule::kAlwaysRequeue).late, k1);
  const auto always = static_cast<std::size_t>(ModifyRule::kAlwaysRequeue);
  EXPECT_EQ(report.rule_differs[always], k1);
  EXPECT_EQ(report.book_held_where_differs[always], k1);
  EXPECT_EQ(report.rule_tests_held[always], k0);
  EXPECT_TRUE(report.ok());
}

TYPED_TEST(ShadowRules, APriceChangeLosesPriorityUnderEveryRule) {
  StreamBuilder s = three_bids();
  s.modify(1, Side::kBid, px(28999, 3), 5).last();
  s.modify(1, Side::kBid, px(29000), 5).last();
  s.trade(Side::kAsk, px(29000), 7).fill(2, Side::kBid, px(29000), 7);
  s.cancel(2, Side::kBid, px(29000), 7).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.rule_tests, k0);
  EXPECT_EQ(report.score(ModifyRule::kNeverRequeue).agreed, std::uint64_t{3});
  EXPECT_TRUE(report.ok());
}

// The stream publishes order 1's refresh first; the venue queued it second.
TYPED_TEST(ShadowRules, TwoIcebergsRefreshedInOneEventAreNamedWhenTheirOrderShows) {
  StreamBuilder s;
  s.add(50, Side::kAsk, px(29001), 9).last();
  s.add(1, Side::kBid, px(29000), 1).last();
  s.add(2, Side::kBid, px(29000), 1).last();
  s.trade(Side::kAsk, px(29000), 3)
      .fill(1, Side::kBid, px(29000), 2)
      .fill(2, Side::kBid, px(29000), 1);
  s.modify(1, Side::kBid, px(29000), 1).modify(2, Side::kBid, px(29000), 1).last();
  s.trade(Side::kAsk, px(29000), 1).fill(2, Side::kBid, px(29000), 1);
  s.modify(2, Side::kBid, px(29000), 1).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.count(ShadowCause::kRefreshOrder), k1);
  EXPECT_EQ(report.score(ModifyRule::kBook).early, k1);
  EXPECT_EQ(report.count(ShadowCause::kUnexplained), k0);
  EXPECT_TRUE(report.ok());
}

TYPED_TEST(ShadowRules, TwoIcebergsRefreshedTogetherAreNotExcusedWhereNeitherWasFilled) {
  StreamBuilder s;
  s.add(50, Side::kAsk, px(29001), 9).last();
  s.add(1, Side::kBid, px(29000), 1).last();
  s.add(2, Side::kBid, px(29000), 1).last();
  s.add(3, Side::kBid, px(28999, 3), 6).last();
  s.trade(Side::kAsk, px(29000), 3)
      .fill(1, Side::kBid, px(29000), 2)
      .fill(2, Side::kBid, px(29000), 1);
  s.modify(1, Side::kBid, px(29000), 1).modify(2, Side::kBid, px(29000), 1).last();
  s.trade(Side::kAsk, px(28999, 3), 2).fill(3, Side::kBid, px(28999, 3), 2);
  s.modify(3, Side::kBid, px(28999, 3), 4).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.score(ModifyRule::kBook).early, std::uint64_t{2});
  EXPECT_EQ(report.count(ShadowCause::kRefreshOrder), k0);
  EXPECT_EQ(report.count(ShadowCause::kPriorityBreach), std::uint64_t{2});
}

TYPED_TEST(ShadowFaults, AnIcebergFilledInTheBooksOrderDoesNotExcuseTheOneRefreshedBehindIt) {
  StreamBuilder s;
  s.add(50, Side::kAsk, px(29001), 9).last();
  s.add(1, Side::kBid, px(29000), 1).last();
  s.add(2, Side::kBid, px(29000), 1).last();
  s.trade(Side::kAsk, px(29000), 3)
      .fill(1, Side::kBid, px(29000), 2)
      .fill(2, Side::kBid, px(29000), 1);
  s.modify(1, Side::kBid, px(29000), 1).modify(2, Side::kBid, px(29000), 1).last();
  s.trade(Side::kAsk, px(29000), 1).fill(1, Side::kBid, px(29000), 1);
  s.modify(1, Side::kBid, px(29000), 1).last();

  const ShadowReport sound = shadow<TypeParam>(s);
  const ShadowReport faulty = shadow<TypeParam, CountsNoFillAhead>(s);

  EXPECT_EQ(sound.score(ModifyRule::kBook).agreed, std::uint64_t{4});
  EXPECT_TRUE(sound.ok());
  EXPECT_EQ(faulty.score(ModifyRule::kBook).early, k1);
  EXPECT_EQ(faulty.count(ShadowCause::kRefreshOrder), k0);
  EXPECT_EQ(faulty.count(ShadowCause::kUnexplained), k1);
  EXPECT_FALSE(faulty.ok());
}

TYPED_TEST(ShadowFaults, AKernelThatFallsShortOfAFillIsNotExcusedByTheWithdrawal) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 2).fill(1, Side::kBid, px(29000), 2);
  s.cancel(1, Side::kBid, px(29000), 5).last();

  const ShadowReport faulty = shadow<TypeParam, SeesItsOwnOrder>(s);

  EXPECT_EQ(faulty.score(ModifyRule::kBook).late_lots, std::uint64_t{2});
  EXPECT_EQ(faulty.count(ShadowCause::kWithdrawnUnreached), k0);
  EXPECT_EQ(faulty.count(ShadowCause::kUnexplained), k1);
  EXPECT_FALSE(faulty.ok());
}

// The seventh lot is unattributed. That explains what reached orders 2 and 3,
// not why order 1 was brought too few.
TYPED_TEST(ShadowFaults, AKernelThatFallsShortOfAFillIsNotExcusedByUnattributedLots) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 7)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(2, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).modify(2, Side::kBid, px(29000), 6).last();

  const ShadowReport sound = shadow<TypeParam>(s);
  const ShadowReport faulty = shadow<TypeParam, SeesItsOwnOrder>(s);

  EXPECT_EQ(sound.count(ShadowCause::kUnattributed), std::uint64_t{2});
  EXPECT_TRUE(sound.ok());
  EXPECT_EQ(faulty.score(ModifyRule::kBook).late_lots, std::uint64_t{3});
  EXPECT_EQ(faulty.count(ShadowCause::kUnexplained), k1);
  EXPECT_FALSE(faulty.ok());
}

TYPED_TEST(ShadowFaults, AKernelThatFillsAnOrderWholeOnAnyReachShowsAsEarly) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 6)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(2, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).modify(2, Side::kBid, px(29000), 6).last();

  const ShadowReport sound = shadow<TypeParam>(s);
  const ShadowReport faulty = shadow<TypeParam, WholeOnAnyReach>(s);

  EXPECT_EQ(sound.score(ModifyRule::kBook).early, k0);
  EXPECT_EQ(faulty.score(ModifyRule::kBook).early, k1);
  EXPECT_EQ(faulty.score(ModifyRule::kBook).early_lots, std::uint64_t{6});
  EXPECT_EQ(faulty.twins_early, k1);
  EXPECT_EQ(faulty.count(ShadowCause::kUnexplained), k1);
  EXPECT_FALSE(faulty.ok());
}

TYPED_TEST(ShadowFaults, AKernelThatMissesTradeThroughShowsAsLate) {
  StreamBuilder s;
  s.add(50, Side::kAsk, px(29001), 9).last();
  s.add(1, Side::kBid, px(29000), 5).last();
  s.add(2, Side::kBid, px(28999, 3), 6).last();
  s.trade(Side::kAsk, px(28999, 3), 2).fill(2, Side::kBid, px(28999, 3), 2);
  s.cancel(1, Side::kBid, px(29000), 5).modify(2, Side::kBid, px(28999, 3), 4).last();

  const ShadowReport sound = shadow<TypeParam>(s);
  const ShadowReport faulty = shadow<TypeParam, BlindToThrough>(s);

  EXPECT_EQ(sound.score(ModifyRule::kBook).late, k0);
  EXPECT_EQ(sound.score(ModifyRule::kBook).withdrawn, k1);
  EXPECT_EQ(faulty.score(ModifyRule::kBook).late, k1);
  EXPECT_EQ(faulty.score(ModifyRule::kBook).withdrawn, k0);
  EXPECT_EQ(faulty.count(ShadowCause::kUnexplained), k1);
  EXPECT_FALSE(faulty.ok());
}

// Every filled order's twin still gets its fill, because the print holds it.
// Only the order the venue skipped shows the fault.
TYPED_TEST(ShadowFaults, AKernelThatCountsEveryFillAheadShowsOnlyOnAnOrderTheVenueWithdrew) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 8)
      .fill(2, Side::kBid, px(29000), 7)
      .fill(3, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).cancel(2, Side::kBid, px(29000), 7);
  s.modify(3, Side::kBid, px(29000), 3).last();

  const ShadowReport sound = shadow<TypeParam>(s);
  const ShadowReport faulty = shadow<TypeParam, CountsEveryFillAhead>(s);

  EXPECT_EQ(sound.score(ModifyRule::kBook).agreed, std::uint64_t{2});
  EXPECT_EQ(faulty.score(ModifyRule::kBook).agreed, std::uint64_t{2});
  EXPECT_EQ(sound.score(ModifyRule::kBook).withdrawn, k1);
  EXPECT_EQ(faulty.score(ModifyRule::kBook).late, k1);
  EXPECT_EQ(faulty.count(ShadowCause::kWithdrawnUnreached), k0);
  EXPECT_EQ(faulty.count(ShadowCause::kUnexplained), k1);
  EXPECT_FALSE(faulty.ok());
}

// The venue reaches order 1's third lot, from its next tranche, only after order
// 2. Counted as shown, it leaves nothing for order 2's twin.
TYPED_TEST(ShadowFaults, AKernelThatTakesHiddenLotsForShownIsNotExcusedByTheWithdrawal) {
  StreamBuilder s;
  s.add(50, Side::kAsk, px(29001), 9).last();
  s.add(1, Side::kBid, px(29000), 2).last();
  s.add(2, Side::kBid, px(29000), 7).last();
  s.trade(Side::kAsk, px(29000), 3).fill(1, Side::kBid, px(29000), 3);
  s.cancel(2, Side::kBid, px(29000), 7).modify(1, Side::kBid, px(29000), 1).last();

  const ShadowReport sound = shadow<TypeParam>(s);
  const ShadowReport faulty = shadow<TypeParam, TakesHiddenLotsForShown>(s);

  EXPECT_EQ(sound.score(ModifyRule::kBook).withdrawn, k1);
  EXPECT_TRUE(sound.ok());
  EXPECT_EQ(faulty.score(ModifyRule::kBook).late, k1);
  EXPECT_EQ(faulty.count(ShadowCause::kWithdrawnUnreached), k0);
  EXPECT_EQ(faulty.count(ShadowCause::kUnexplained), k1);
  EXPECT_FALSE(faulty.ok());
}

// The book holds order 101 a tick below. It came up to this price inside the
// event, so it is behind everything resting here.
TYPED_TEST(ShadowFaults, AKernelThatMisplacesAnOrderFilledOffItsPriceIsNotExcusedByTheWithdrawal) {
  StreamBuilder s = testing::opening_snapshot();
  s.add(1, Side::kBid, px(29000), 5).last();
  s.trade(Side::kAsk, px(29000), 3).fill(101, Side::kBid, px(29000), 3);
  s.cancel(1, Side::kBid, px(29000), 5).modify(101, Side::kBid, px(28999, 3), 4).last();

  const ShadowReport sound = shadow<TypeParam>(s);
  const ShadowReport faulty = shadow<TypeParam, TakesAnOrderToRestWhereItIsFilled>(s);

  EXPECT_EQ(sound.score(ModifyRule::kBook).withdrawn, k1);
  EXPECT_TRUE(sound.ok());
  EXPECT_EQ(faulty.score(ModifyRule::kBook).late, k1);
  EXPECT_EQ(faulty.count(ShadowCause::kWithdrawnUnreached), k0);
  EXPECT_EQ(faulty.count(ShadowCause::kUnexplained), k1);
  EXPECT_FALSE(faulty.ok());
}

// The venue trades at a worse price only once it is done with the better one, so
// no twin is held to what a print through it brought.
TYPED_TEST(ShadowFaults, HowMuchAPrintThroughATwinBringsIsNotSomethingTheComparisonCanSee) {
  const std::vector<MboMsg> stream = testing::fifo_stream(30'000);

  const ShadowReport sound = shadow<TypeParam>(stream);
  const ShadowReport everything = shadow<TypeParam, ThroughBringsEverything>(stream);
  const ShadowReport one_lot = shadow<TypeParam, ThroughBringsOneLot>(stream);

  for (const ShadowReport* wrong : {&everything, &one_lot}) {
    EXPECT_TRUE(wrong->ok());
    for (std::size_t rule = 0; rule < kModifyRules; ++rule) {
      EXPECT_EQ(wrong->rules[rule].agreed, sound.rules[rule].agreed);
      EXPECT_EQ(wrong->rules[rule].withdrawn, sound.rules[rule].withdrawn);
      EXPECT_EQ(wrong->rules[rule].early, sound.rules[rule].early);
      EXPECT_EQ(wrong->rules[rule].late, sound.rules[rule].late);
    }
  }
}

TYPED_TEST(ShadowFaults, AKernelThatFindsNoOrderCannotExcuseItself) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 6)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(2, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).modify(2, Side::kBid, px(29000), 6).last();

  const ShadowReport faulty = shadow<TypeParam, FindsNoOrder>(s);

  EXPECT_EQ(faulty.counters.fills_on_unknown_orders, std::uint64_t{2});
  EXPECT_EQ(faulty.score(ModifyRule::kBook).late, std::uint64_t{2});
  EXPECT_EQ(faulty.count(ShadowCause::kUnplacedFill), k0);
  EXPECT_EQ(faulty.count(ShadowCause::kUnexplained), std::uint64_t{2});
  EXPECT_FALSE(faulty.ok());
}

TYPED_TEST(ShadowFaults, TheUnexplainedDisagreementIsListedHoweverManyExplainedOnesCameFirst) {
  StreamBuilder s;
  s.add(50, Side::kAsk, px(29001), 9).last();
  std::uint64_t id = 100;
  for (int i = 0; i < 20; ++i) {
    const std::uint64_t front = id++;
    const std::uint64_t behind = id++;
    s.add(front, Side::kBid, px(29000), 5).last();
    s.add(behind, Side::kBid, px(29000), 5).last();
    s.trade(Side::kAsk, px(29000), 5).fill(front, Side::kBid, px(29000), 5);
    s.cancel(front, Side::kBid, px(29000), 5).cancel(behind, Side::kBid, px(29000), 5).last();
  }
  s.add(1, Side::kBid, px(29000), 5).last();
  s.add(2, Side::kBid, px(28999, 3), 6).last();
  s.trade(Side::kAsk, px(28999, 3), 2).fill(2, Side::kBid, px(28999, 3), 2);
  s.cancel(1, Side::kBid, px(29000), 5).modify(2, Side::kBid, px(28999, 3), 4).last();

  const ShadowReport report = shadow<TypeParam, BlindToThrough>(s);

  EXPECT_EQ(report.count(ShadowCause::kWithdrawnUnreached), std::uint64_t{20});
  EXPECT_EQ(report.count(ShadowCause::kUnexplained), k1);
  ASSERT_EQ(report.disagreements.size(), std::size_t{17});
  const ShadowDisagreement& last = report.disagreements.back();
  EXPECT_EQ(last.cause, ShadowCause::kUnexplained);
  EXPECT_EQ(last.order_id, k1);
  EXPECT_EQ(last.record_index, s.records().size() - 1);
  EXPECT_EQ(report.first_unexplained_record, last.record_index);
  ASSERT_FALSE(report.first_unexplained_context.empty());
  EXPECT_EQ(report.first_unexplained_context.back().order_id, std::uint64_t{2});
}

TYPED_TEST(ShadowFaults, OnAFirstInFirstOutStreamTheSoundKernelIsCleanAndEachFaultShows) {
  const std::vector<MboMsg> stream = testing::fifo_stream(30'000);

  const ShadowReport sound = shadow<TypeParam>(stream);
  const ShadowReport whole = shadow<TypeParam, WholeOnAnyReach>(stream);
  const ShadowReport no_through = shadow<TypeParam, BlindToThrough>(stream);
  const ShadowReport sighted = shadow<TypeParam, SeesItsOwnOrder>(stream);
  const ShadowReport all_ahead = shadow<TypeParam, CountsEveryFillAhead>(stream);
  const ShadowReport finds_none = shadow<TypeParam, FindsNoOrder>(stream);
  const ShadowScore& score = sound.score(ModifyRule::kBook);

  EXPECT_GT(score.compared, std::uint64_t{5'000});
  EXPECT_GT(score.withdrawn, std::uint64_t{20});
  EXPECT_EQ(score.early, k0);
  EXPECT_EQ(score.late, sound.count(ShadowCause::kWithdrawnUnreached));
  EXPECT_GT(score.late, k0);
  EXPECT_TRUE(sound.ok());
  EXPECT_TRUE(sound.reconciles());

  EXPECT_GT(whole.score(ModifyRule::kBook).early, std::uint64_t{500});
  EXPECT_EQ(whole.score(ModifyRule::kBook).late, score.late);
  EXPECT_FALSE(whole.ok());
  EXPECT_GT(no_through.score(ModifyRule::kBook).late, score.late);
  EXPECT_EQ(no_through.score(ModifyRule::kBook).early, k0);
  EXPECT_FALSE(no_through.ok());
  EXPECT_GT(sighted.score(ModifyRule::kBook).late, std::uint64_t{500});
  EXPECT_FALSE(sighted.ok());
  EXPECT_EQ(all_ahead.score(ModifyRule::kBook).agreed, score.agreed);
  EXPECT_LT(all_ahead.score(ModifyRule::kBook).withdrawn, score.withdrawn);
  EXPECT_FALSE(all_ahead.ok());
  EXPECT_FALSE(finds_none.ok());
}

// The book's rule may fall short only where the venue withdrew an order no print
// had reached, which is the feed's limit and not the rule's.
TYPED_TEST(ShadowRules, OnAFirstInFirstOutStreamTheBooksRuleHoldsWhereTheOthersDoNot) {
  const ShadowReport report = shadow<TypeParam>(testing::fifo_stream(30'000));
  const auto book = static_cast<std::size_t>(ModifyRule::kBook);
  const auto never = static_cast<std::size_t>(ModifyRule::kNeverRequeue);
  const auto always = static_cast<std::size_t>(ModifyRule::kAlwaysRequeue);

  EXPECT_TRUE(report.ok());
  EXPECT_EQ(report.score(ModifyRule::kBook).early, k0);
  EXPECT_GT(report.rule_tests, std::uint64_t{50});
  EXPECT_LE(report.rule_tests - report.rule_tests_held[book],
            report.count(ShadowCause::kWithdrawnUnreached));
  EXPECT_GT(report.rule_tests_held[book], report.rule_tests_held[never]);
  EXPECT_GT(report.rule_tests_held[book], report.rule_tests_held[always]);
  EXPECT_GT(report.rule_differs[never], std::uint64_t{20});
  EXPECT_GT(report.book_held_where_differs[never], report.rule_held_where_differs[never]);
  EXPECT_GT(report.rule_differs[always], k0);
  EXPECT_GT(report.book_held_where_differs[always], report.rule_held_where_differs[always]);
}

TYPED_TEST(ShadowScope, OnlyOrdersAddedInContinuousTradingAreFollowed) {
  StreamBuilder s = testing::opening_snapshot();
  const std::uint64_t opens = s.next_ts_event() + 2 * 1'000'000;
  // Two orders before the open, the uncross that fills one, and one after.
  s.add(1, Side::kBid, px(29000), 5).last();
  s.add(2, Side::kBid, px(29000), 7).last();
  s.trade(Side::kNone, px(29000), 5).fill(1, Side::kNone, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).last();
  s.add(3, Side::kBid, px(29000), 4).last();
  s.trade(Side::kAsk, px(29000), 10).fill(100, Side::kBid, px(29000), 10);
  s.cancel(100, Side::kBid, px(29000), 10).last();

  const ShadowReport report =
      shadow<TypeParam>(s, {status(kIid, kStatusActionTrading, kTriStateYes, kTriStateYes, opens)});

  EXPECT_EQ(report.orders, std::uint64_t{7});
  EXPECT_EQ(report.excluded_snapshot, std::uint64_t{4});
  EXPECT_EQ(report.excluded_outside_trading, std::uint64_t{2});
  EXPECT_EQ(report.twins, k1);
  EXPECT_EQ(report.events, std::uint64_t{2});
  // The snapshot's order 100. The uncross's fill is not counted.
  EXPECT_EQ(report.fills_without_a_twin, k1);
  EXPECT_EQ(report.score(ModifyRule::kBook).compared, k1);
  EXPECT_EQ(report.score(ModifyRule::kBook).agreed, k1);
  EXPECT_TRUE(report.reconciles());
}

TYPED_TEST(ShadowScope, AnOrderAddedAndGoneInsideOneEventIsNeverATwin) {
  StreamBuilder s = three_bids();
  s.add(9, Side::kBid, px(29000), 3).cancel(9, Side::kBid, px(29000), 3).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.orders, std::uint64_t{5});
  EXPECT_EQ(report.excluded_never_rested, k1);
  EXPECT_EQ(report.twins, std::uint64_t{4});
  EXPECT_TRUE(report.reconciles());
}

TYPED_TEST(ShadowScope, AHaltEndsEveryTwinAndTheEventThatTrippedItStillCounts) {
  StreamBuilder s = three_bids();
  const std::uint64_t halted = s.next_ts_event();
  s.trade(Side::kAsk, px(29000), 5).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).last();
  s.trade(Side::kAsk, px(29000), 7).fill(2, Side::kBid, px(29000), 7);
  s.cancel(2, Side::kBid, px(29000), 7).last();

  const ShadowReport report =
      shadow<TypeParam>(s, {status(kIid, kStatusActionTrading, kTriStateYes, kTriStateYes, kBaseTs),
                            status(kIid, kStatusActionPreOpen, kTriStateNo, kTriStateYes, halted)});

  // The halt left no twin to see the second print.
  EXPECT_EQ(report.score(ModifyRule::kBook).compared, std::uint64_t{3});
  EXPECT_EQ(report.twins_cut_short, std::uint64_t{3});
  EXPECT_EQ(report.fills_without_a_twin, k0);
  EXPECT_EQ(report.events, std::uint64_t{5});
  EXPECT_TRUE(report.reconciles());
}

TYPED_TEST(ShadowScope, AClearEndsEveryTwin) {
  StreamBuilder s = three_bids();
  s.clear().last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.twins_cut_short, std::uint64_t{4});
  EXPECT_EQ(report.twins_untested, std::uint64_t{4});
  EXPECT_TRUE(report.reconciles());
}

TYPED_TEST(ShadowScope, ASnapshotEndsTheEventTheDataBrokeOff) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 2).fill(1, Side::kBid, px(29000), 2);
  s.add(9, Side::kBid, px(29000), 4);
  s.clear();
  s.add(9, Side::kBid, px(29000), 4).snapshot();
  s.add(50, Side::kAsk, px(29001), 9).snapshot().last();
  s.modify(9, Side::kBid, px(29000), 3).add(10, Side::kBid, px(29000), 3).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.unfinished_events, k1);
  EXPECT_EQ(report.orders, std::uint64_t{7});
  EXPECT_EQ(report.excluded_snapshot, std::uint64_t{2});
  EXPECT_EQ(report.twins, std::uint64_t{5});
  EXPECT_TRUE(report.reconciles());
}

TYPED_TEST(ShadowScope, AHaltDuringAGapIsSeenByTheFirstEventAfterIt) {
  StreamBuilder s = three_bids();
  s.trade(Side::kAsk, px(29000), 2).fill(1, Side::kBid, px(29000), 2);
  s.clear();
  s.add(9, Side::kBid, px(29000), 4).snapshot().last();
  const std::uint64_t halted = s.next_ts_event() - 1;
  s.add(10, Side::kBid, px(29000), 3).last();

  const ShadowReport report =
      shadow<TypeParam>(s, {status(kIid, kStatusActionTrading, kTriStateYes, kTriStateYes, kBaseTs),
                            status(kIid, kStatusActionPreOpen, kTriStateNo, kTriStateYes, halted)});

  EXPECT_EQ(report.excluded_outside_trading, k1);
  EXPECT_EQ(report.twins, std::uint64_t{4});
  EXPECT_TRUE(report.reconciles());
}

TYPED_TEST(ShadowScope, AnotherInstrumentsOrdersAreNotFollowed) {
  StreamBuilder s = three_bids();
  s.instrument(42019315).add(70, Side::kBid, px(29000), 9).last();
  s.trade(Side::kAsk, px(29000), 9).fill(70, Side::kBid, px(29000), 9);
  s.cancel(70, Side::kBid, px(29000), 9).last();

  const ShadowReport report = shadow<TypeParam>(s);

  EXPECT_EQ(report.orders, std::uint64_t{4});
  EXPECT_EQ(report.prints, k0);
  EXPECT_EQ(report.score(ModifyRule::kBook).compared, k0);
}

TEST(ShadowAcrossBooks, TheTwoBooksGiveTheSamePredictionsOnARoughStream) {
  const std::vector<MboMsg> stream = testing::rough_stream(40'000, testing::kTestInstruments);

  const ShadowReport reference = shadow<Book>(stream);
  const ShadowReport fast = shadow<FastBook>(stream);

  EXPECT_GT(reference.score(ModifyRule::kBook).compared, std::uint64_t{1'000});
  EXPECT_GT(reference.rule_tests, k0);
  EXPECT_EQ(fast.digest, reference.digest);
  EXPECT_EQ(fast.twins, reference.twins);
  for (std::size_t rule = 0; rule < kModifyRules; ++rule) {
    EXPECT_EQ(fast.rules[rule].agreed, reference.rules[rule].agreed);
    EXPECT_EQ(fast.rules[rule].early, reference.rules[rule].early);
    EXPECT_EQ(fast.rules[rule].late, reference.rules[rule].late);
  }
  EXPECT_TRUE(reference.reconciles());
}

}  // namespace
}  // namespace bookreplay
