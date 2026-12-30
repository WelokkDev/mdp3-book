#include "bookreplay/book.hpp"
#include "bookreplay/dbn.hpp"
#include "bookreplay/definition.hpp"
#include "bookreplay/fast_book.hpp"
#include "bookreplay/mbo_source.hpp"
#include "bookreplay/order.hpp"
#include "bookreplay/queue_replay.hpp"
#include "bookreplay/replay_invariants.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "book_types.hpp"
#include "queue_rig.hpp"
#include "toy_stream.hpp"

namespace bookreplay {
namespace {

using testing::before_next;
using testing::kBaseTs;
using testing::limit_order;
using testing::make_book;
using testing::market_order;
using testing::px;
using testing::queue_config;
using testing::QueueRig;
using testing::status;
using testing::stop_limit_order;
using testing::stop_order;
using testing::StreamBuilder;
using testing::ticks;

static_assert(QueueBook<Book>);
static_assert(QueueBook<FastBook>);
static_assert(ReplayLike<QueueReplay<Book>>);
static_assert(ReplayLike<QueueReplay<FastBook>>);

constexpr std::uint32_t kIid = 42004177;
constexpr std::uint32_t kOtherIid = 42019315;
constexpr std::uint64_t k0 = 0;
constexpr std::uint64_t k1 = 1;

StreamBuilder one_bid() {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5).add(50, Side::kAsk, px(29001), 9).last();
  return s;
}

StreamBuilder two_bids() {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5)
      .add(2, Side::kBid, px(29000), 7)
      .add(50, Side::kAsk, px(29001), 9)
      .last();
  return s;
}

StreamBuilder three_asks() {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5);
  s.add(200, Side::kAsk, px(29000, 1), 10).add(201, Side::kAsk, px(29000, 2), 7);
  s.add(202, Side::kAsk, px(29000, 3), 4).last();
  return s;
}

QueueReplayConfig crediting_crossings() {
  QueueReplayConfig config = queue_config();
  config.credit_crossings = true;
  return config;
}

std::int64_t capture(const MboMsg& rec) {
  return static_cast<std::int64_t>(rec.ts_recv);
}

std::int64_t venue(const MboMsg& rec) {
  return static_cast<std::int64_t>(rec.hd.ts_event);
}

BOOKREPLAY_BOOK_SUITE(QueuePosition);
BOOKREPLAY_BOOK_SUITE(QueueIceberg);
BOOKREPLAY_BOOK_SUITE(TradeThrough);
BOOKREPLAY_BOOK_SUITE(CrossingRest);
BOOKREPLAY_BOOK_SUITE(SharedQueue);
BOOKREPLAY_BOOK_SUITE(Attribution);
BOOKREPLAY_BOOK_SUITE(Arrival);
BOOKREPLAY_BOOK_SUITE(CancelRace);
BOOKREPLAY_BOOK_SUITE(Depth);
BOOKREPLAY_BOOK_SUITE(StopOrder);
BOOKREPLAY_BOOK_SUITE(Session);
BOOKREPLAY_BOOK_SUITE(Clock);
BOOKREPLAY_BOOK_SUITE(Cursor);
BOOKREPLAY_BOOK_SUITE(Linkage);

TYPED_TEST(QueuePosition, APrintOfExactlyTheQuantityAheadDoesNotFill) {
  StreamBuilder s = two_bids();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  s.trade(Side::kAsk, px(29000), 12)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(2, Side::kBid, px(29000), 7);
  s.cancel(1, Side::kBid, px(29000), 5).cancel(2, Side::kBid, px(29000), 7).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 3, joins));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kLive);
  EXPECT_EQ(rig.order(1).queue_ahead_at_arrival, std::uint64_t{12});
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(QueuePosition, OneLotMoreFillsOneLotAtThePrintsInstant) {
  StreamBuilder s = two_bids();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  s.trade(Side::kAsk, px(29000), 13)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(2, Side::kBid, px(29000), 7);
  s.fill(3, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).cancel(2, Side::kBid, px(29000), 7);
  s.modify(3, Side::kBid, px(29000), 3).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 3, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  const MboMsg& print = rig.first(Action::kTrade);
  EXPECT_EQ(fills[0].qty, 1U);
  EXPECT_EQ(fills[0].remaining, 2U);
  EXPECT_EQ(fills[0].price, px(29000));
  EXPECT_EQ(fills[0].price_ticks, ticks(29000));
  EXPECT_EQ(fills[0].ts_ns, capture(print));
  EXPECT_EQ(fills[0].ts_event, venue(print));
  EXPECT_EQ(fills[0].sequence, print.sequence);
  EXPECT_EQ(fills[0].print_size, 13U);
  EXPECT_EQ(fills[0].aggressor, Side::kAsk);
  EXPECT_EQ(fills[0].reason, FillReason::kQueueReached);
  EXPECT_EQ(fills[0].walk_level, 0U);
  EXPECT_EQ(rig.stats().queue_fills, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(QueuePosition, ACancelAheadLetsAPrintOfItsOwnSizeFillIt) {
  StreamBuilder s = two_bids();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  s.cancel(1, Side::kBid, px(29000), 5).last();
  s.cancel(2, Side::kBid, px(29000), 7).last();
  s.trade(Side::kAsk, px(29000), 3).fill(3, Side::kBid, px(29000), 3);
  s.modify(3, Side::kBid, px(29000), 1).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 3, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 3U);
  EXPECT_EQ(rig.order(1).status, OrderStatus::kFilled);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(QueuePosition, ACancelBehindChangesNothing) {
  StreamBuilder s = two_bids();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  s.cancel(3, Side::kBid, px(29000), 4).last();
  s.trade(Side::kAsk, px(29000), 12)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(2, Side::kBid, px(29000), 7);
  s.cancel(1, Side::kBid, px(29000), 5).cancel(2, Side::kBid, px(29000), 7).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 3, joins));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(QueuePosition, AnOrderAheadThatGrowsMovesBehindAndItsFillThenReachesUs) {
  StreamBuilder s = two_bids();
  const std::int64_t joins = before_next(s);
  s.modify(1, Side::kBid, px(29000), 9).last();
  s.trade(Side::kAsk, px(29000), 8)
      .fill(2, Side::kBid, px(29000), 7)
      .fill(1, Side::kBid, px(29000), 1);
  s.cancel(2, Side::kBid, px(29000), 7).modify(1, Side::kBid, px(29000), 8).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 2, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 1U);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(QueuePosition, AnOrderAheadThatShrinksStaysAheadWithLess) {
  StreamBuilder s = two_bids();
  const std::int64_t joins = before_next(s);
  s.modify(2, Side::kBid, px(29000), 3).last();
  s.add(3, Side::kBid, px(29000), 4).last();
  s.trade(Side::kAsk, px(29000), 9)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(2, Side::kBid, px(29000), 3);
  s.fill(3, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).cancel(2, Side::kBid, px(29000), 3);
  s.modify(3, Side::kBid, px(29000), 3).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 2, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 1U);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(QueuePosition, AnAskRestsAndFillsTheSameWayOnItsOwnSide) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5).add(50, Side::kAsk, px(29001), 9).last();
  const std::int64_t joins = before_next(s);
  s.add(51, Side::kAsk, px(29001), 6).last();
  s.trade(Side::kBid, px(29001), 11)
      .fill(50, Side::kAsk, px(29001), 9)
      .fill(51, Side::kAsk, px(29001), 2);
  s.cancel(50, Side::kAsk, px(29001), 9).modify(51, Side::kAsk, px(29001), 4).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kAsk, ticks(29001), 5, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_EQ(fills[0].price, px(29001));
  EXPECT_EQ(fills[0].aggressor, Side::kBid);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(QueuePosition, SeveralPrintsAtOnePriceInOneEventEachBringTheirOwn) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 6).last();
  s.trade(Side::kAsk, px(29000), 5).fill(1, Side::kBid, px(29000), 5);
  s.trade(Side::kAsk, px(29000), 2).fill(3, Side::kBid, px(29000), 2);
  s.trade(Side::kAsk, px(29000), 1).fill(3, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).modify(3, Side::kBid, px(29000), 3).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 4, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_EQ(fills[0].print_size, 2U);
  EXPECT_EQ(fills[1].qty, 1U);
  EXPECT_EQ(fills[1].print_size, 1U);
  EXPECT_LT(fills[0].ts_ns, fills[1].ts_ns);
  EXPECT_EQ(fills[0].ts_event, fills[1].ts_event);
  EXPECT_EQ(rig.order(1).remaining, 1U);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(QueuePosition, ARecordOfAnotherInstrumentAtTheSamePriceBringsNothing) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 6).last();
  s.instrument(kOtherIid).add(70, Side::kBid, px(29000), 9).last();
  s.trade(Side::kAsk, px(29000), 9).fill(70, Side::kBid, px(29000), 9);
  s.cancel(70, Side::kBid, px(29000), 9).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 4, joins));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.stats().prints, k0);
  EXPECT_TRUE(rig.clean());
}

// A real file folds both fills into one F with the M after it; the venue's
// own order has the M between them.
TYPED_TEST(QueueIceberg, WhatAnIcebergTakesBeyondItsDisplayReachesUsFirst) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 2).add(50, Side::kAsk, px(29001), 9).last();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  s.trade(Side::kAsk, px(29000), 7)
      .fill(1, Side::kBid, px(29000), 2)
      .modify(1, Side::kBid, px(29000), 2);
  s.fill(3, Side::kBid, px(29000), 4).fill(1, Side::kBid, px(29000), 1);
  s.cancel(3, Side::kBid, px(29000), 4).modify(1, Side::kBid, px(29000), 1).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 5, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 5U);
  EXPECT_EQ(rig.order(1).status, OrderStatus::kFilled);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(QueueIceberg, OneFillLargerThanTheDisplayIsSplitAtTheDisplay) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 2).add(50, Side::kAsk, px(29001), 9).last();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  s.trade(Side::kAsk, px(29000), 7)
      .fill(3, Side::kBid, px(29000), 4)
      .fill(1, Side::kBid, px(29000), 3);
  s.cancel(3, Side::kBid, px(29000), 4).modify(1, Side::kBid, px(29000), 1).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 5, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 5U);
  EXPECT_EQ(rig.stats().hidden_lots, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(TradeThrough, APrintAtAWorsePriceBringsUsEveryLotOfItAndNoMore) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.trade(Side::kAsk, px(29000), 2).fill(1, Side::kBid, px(29000), 2);
  s.modify(1, Side::kBid, px(29000), 3).last();
  s.trade(Side::kAsk, px(29000), 3).fill(1, Side::kBid, px(29000), 3);
  s.cancel(1, Side::kBid, px(29000), 3).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 4, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_EQ(fills[0].remaining, 2U);
  EXPECT_EQ(fills[0].price, px(29000, 1));
  EXPECT_EQ(fills[0].print_size, 2U);
  EXPECT_EQ(fills[0].reason, FillReason::kLimitThrough);
  EXPECT_EQ(fills[1].qty, 2U);
  EXPECT_EQ(fills[1].print_size, 3U);
  EXPECT_EQ(rig.order(1).status, OrderStatus::kFilled);
  EXPECT_EQ(rig.stats().through_fills, std::uint64_t{2});
  EXPECT_EQ(rig.stats().through_with_visible_ahead, k0);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(TradeThrough, OurOrdersAtBetterPricesShareAPrintBestPriceFirst) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.trade(Side::kAsk, px(29000), 3).fill(1, Side::kBid, px(29000), 3);
  s.modify(1, Side::kBid, px(29000), 2).last();

  const auto run = [&](bool share) {
    QueueReplayConfig config = queue_config();
    config.orders_share_queue = share;
    QueueRig<TypeParam> rig{s, config};
    rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 2, joins));
    rig.submit(limit_order(2, Side::kBid, ticks(29000, 2), 2, joins));
    const std::vector<Fill> fills = rig.run();
    EXPECT_TRUE(rig.clean());
    return fills;
  };

  const std::vector<Fill> shared = run(true);
  ASSERT_EQ(shared.size(), std::size_t{2});
  EXPECT_EQ(shared[0].order_id, OrderId{2});
  EXPECT_EQ(shared[0].qty, 2U);
  EXPECT_EQ(shared[1].order_id, OrderId{1});
  EXPECT_EQ(shared[1].qty, 1U);

  const std::vector<Fill> alone = run(false);
  ASSERT_EQ(alone.size(), std::size_t{2});
  EXPECT_EQ(alone[0].qty, 2U);
  EXPECT_EQ(alone[1].qty, 2U);
}

TYPED_TEST(TradeThrough, AnAskOfOursIsTradedThroughByABuyerAbove) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.trade(Side::kBid, px(29001), 4).fill(50, Side::kAsk, px(29001), 4);
  s.modify(50, Side::kAsk, px(29001), 5).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kAsk, ticks(29000, 3), 6, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 4U);
  EXPECT_EQ(fills[0].price, px(29000, 3));
  EXPECT_EQ(fills[0].aggressor, Side::kBid);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(TradeThrough, WithAnOlderOrderStillRestingAtOurPriceItFillsAndIsCounted) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5).add(2, Side::kBid, px(28999, 3), 6);
  s.add(50, Side::kAsk, px(29001), 9).last();
  const std::int64_t joins = before_next(s);
  s.trade(Side::kAsk, px(28999, 3), 2).fill(2, Side::kBid, px(28999, 3), 2);
  s.modify(2, Side::kBid, px(28999, 3), 4).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 3, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_EQ(fills[0].price, px(29000));
  EXPECT_EQ(rig.stats().through_with_visible_ahead, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(TradeThrough, APrintOnTheOtherSideOfTheBookIsNotThroughUs) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.trade(Side::kBid, px(29001), 3).fill(50, Side::kAsk, px(29001), 3);
  s.modify(50, Side::kAsk, px(29001), 6).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 4, joins));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CrossingRest, AnOppositeOrderComingToRestOnUsIsCreditedOnce) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(60, Side::kAsk, px(29000, 2), 2).last();
  s.add(61, Side::kAsk, px(29000, 3), 1).last();
  s.modify(60, Side::kAsk, px(29000, 2), 1).last();
  s.add(62, Side::kAsk, px(29000, 1), 4).last();

  QueueRig<TypeParam> rig{s, crediting_crossings()};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 2), 5, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  const MboMsg& placed = rig.records()[2];
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_EQ(fills[0].price, px(29000, 2));
  EXPECT_EQ(fills[0].ts_ns, capture(placed));
  EXPECT_EQ(fills[0].ts_event, venue(placed));
  EXPECT_EQ(fills[0].print_size, 2U);
  EXPECT_EQ(fills[0].aggressor, Side::kAsk);
  EXPECT_EQ(fills[0].reason, FillReason::kCrossed);
  EXPECT_EQ(fills[1].qty, 3U);
  EXPECT_EQ(fills[1].price, px(29000, 2));
  EXPECT_EQ(rig.stats().cross_fills, std::uint64_t{2});
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CrossingRest, AnOrderMovedOntoUsCountsAndOneMovedAlongUsDoesNot) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.modify(50, Side::kAsk, px(29000, 2), 2).last();
  s.modify(50, Side::kAsk, px(29000, 1), 9).last();

  QueueRig<TypeParam> rig{s, crediting_crossings()};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 2), 5, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CrossingRest, AnOrderGoneBeforeItsEventClosesNeverCameToRest) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(60, Side::kAsk, px(29000, 2), 2).cancel(60, Side::kAsk, px(29000, 2), 2).last();

  QueueRig<TypeParam> rig{s, crediting_crossings()};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 2), 5, joins));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_TRUE(rig.clean());
}

StreamBuilder a_seller_rests_what_it_had_left(std::uint64_t resting_id) {
  StreamBuilder s = one_bid();
  s.trade(Side::kAsk, px(29000), 5).aggressor(60).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).add(resting_id, Side::kAsk, px(29000), 4).last();
  return s;
}

TYPED_TEST(CrossingRest, WhatAnAggressorHadLeftWhenItCameToRestOnOurPriceFillsUs) {
  const StreamBuilder s = a_seller_rests_what_it_had_left(60);

  for (const bool crediting : {false, true}) {
    QueueRig<TypeParam> rig{s, crediting ? crediting_crossings() : queue_config()};
    rig.submit(limit_order(1, Side::kBid, ticks(29000), 6, venue(rig.first(Action::kTrade)) - 1));
    const std::vector<Fill> fills = rig.run();

    ASSERT_EQ(fills.size(), std::size_t{1});
    const MboMsg& rested = rig.records().back();
    EXPECT_EQ(fills[0].qty, 4U);
    EXPECT_EQ(fills[0].reason, FillReason::kAggressorRested);
    EXPECT_EQ(fills[0].ts_ns, capture(rested));
    EXPECT_EQ(fills[0].aggressor, Side::kAsk);
    EXPECT_EQ(rig.stats().remainder_fills, k1);
    EXPECT_EQ(rig.stats().cross_fills, k0);
    EXPECT_TRUE(rig.clean());
  }
}

TYPED_TEST(CrossingRest, AnOrderThatRestsInAnotherOrdersTradeIsNotThatAggressor) {
  const StreamBuilder s = a_seller_rests_what_it_had_left(61);

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 6, venue(rig.first(Action::kTrade)) - 1));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.stats().remainder_fills, k0);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CrossingRest, EitherOfTwoAggressorsInAnEventMayBeTheOneThatRests) {
  for (const std::uint64_t rests : {std::uint64_t{60}, std::uint64_t{61}}) {
    StreamBuilder s = one_bid();
    s.add(2, Side::kBid, px(28999, 3), 3).last();
    const std::int64_t joins = before_next(s);
    s.trade(Side::kAsk, px(29000), 5).aggressor(60).fill(1, Side::kBid, px(29000), 5);
    s.trade(Side::kAsk, px(28999, 3), 3).aggressor(61).fill(2, Side::kBid, px(28999, 3), 3);
    s.cancel(1, Side::kBid, px(29000), 5).cancel(2, Side::kBid, px(28999, 3), 3);
    s.add(rests, Side::kAsk, rests == 60 ? px(29000) : px(28999, 3), 4).last();

    QueueRig<TypeParam> rig{s};
    rig.submit(limit_order(1, Side::kBid, ticks(29000), 6, joins));
    const std::vector<Fill> fills = rig.run();

    // Three through us at 28999.75, then three of the four left over.
    ASSERT_EQ(fills.size(), std::size_t{2});
    EXPECT_EQ(fills[0].qty, 3U);
    EXPECT_EQ(fills[0].reason, FillReason::kLimitThrough);
    EXPECT_EQ(fills[1].qty, 3U);
    EXPECT_EQ(fills[1].reason, FillReason::kAggressorRested);
    EXPECT_TRUE(rig.clean());
  }
}

TYPED_TEST(CrossingRest, AnAggressorThatRestsBeforeAnotherPrintsIsCreditedFirst) {
  StreamBuilder s = one_bid();
  s.add(2, Side::kBid, px(28999, 3), 3).last();
  const std::int64_t joins = before_next(s);
  s.trade(Side::kAsk, px(29000), 5).aggressor(60).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).add(60, Side::kAsk, px(29000), 4);
  s.trade(Side::kAsk, px(28999, 3), 3).aggressor(61).fill(2, Side::kBid, px(28999, 3), 3);
  s.cancel(2, Side::kBid, px(28999, 3), 3).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 6, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].qty, 4U);
  EXPECT_EQ(fills[0].reason, FillReason::kAggressorRested);
  EXPECT_EQ(fills[1].qty, 2U);
  EXPECT_EQ(fills[1].reason, FillReason::kLimitThrough);
  EXPECT_LT(fills[0].ts_ns, fills[1].ts_ns);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CrossingRest, AnAggressorOfAnEarlierEventIsNotOneWhenItRestsLater) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.trade(Side::kAsk, px(29000), 2).aggressor(60).fill(1, Side::kBid, px(29000), 2);
  s.modify(1, Side::kBid, px(29000), 3).last();
  s.add(60, Side::kAsk, px(29000, 1), 4).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 5, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_EQ(fills[0].reason, FillReason::kLimitThrough);
  EXPECT_EQ(rig.stats().remainder_fills, k0);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CrossingRest, ARemainderHitAgainInsideItsEventBringsWhatIsLeftOfIt) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.trade(Side::kAsk, px(29000), 5).aggressor(60).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).add(60, Side::kAsk, px(29000), 4);
  s.trade(Side::kBid, px(29000), 2).aggressor(61).fill(60, Side::kAsk, px(29000), 2);
  s.modify(60, Side::kAsk, px(29000), 2).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 6, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_EQ(fills[0].print_size, 2U);
  EXPECT_EQ(fills[0].reason, FillReason::kAggressorRested);
  EXPECT_EQ(rig.stats().remainder_fills, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CrossingRest, TheCallerIsToldWhichOrderACreditCameFromAndMayOnlyLook) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(60, Side::kAsk, px(29000, 2), 2).last();

  QueueRig<TypeParam> rig{s, crediting_crossings()};
  std::vector<std::uint64_t> from;
  int refused = 0;
  rig.engine().on_credit = [&](OrderId id, FillReason reason, const MboMsg& placed) {
    EXPECT_EQ(id, OrderId{1});
    EXPECT_EQ(reason, FillReason::kCrossed);
    from.push_back(placed.order_id);
    try {
      rig.engine().cancel(1);
    } catch (const ReplayError&) {
      ++refused;
    }
  };
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 2), 5, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(from, (std::vector<std::uint64_t>{60}));
  EXPECT_EQ(refused, 1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CrossingRest, AnAskOfOursIsCrossedByABidComingToRestOnIt) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(60, Side::kBid, px(29000, 3), 2).last();

  QueueRig<TypeParam> rig{s, crediting_crossings()};
  rig.submit(limit_order(1, Side::kAsk, ticks(29000, 2), 5, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_EQ(fills[0].price, px(29000, 2));
  EXPECT_EQ(fills[0].aggressor, Side::kBid);
  EXPECT_EQ(fills[0].reason, FillReason::kCrossed);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CrossingRest, AnOrderCreditedOnceIsNotCreditedAgainWhenItComesBack) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(60, Side::kAsk, px(29000, 2), 2).last();
  s.modify(60, Side::kAsk, px(29000, 3), 2).last();
  s.modify(60, Side::kAsk, px(29000, 2), 2).last();

  for (const bool share : {true, false}) {
    QueueReplayConfig config = crediting_crossings();
    config.orders_share_queue = share;
    QueueRig<TypeParam> rig{s, config};
    rig.submit(limit_order(1, Side::kBid, ticks(29000, 2), 5, joins));
    const std::vector<Fill> fills = rig.run();

    ASSERT_EQ(fills.size(), std::size_t{1});
    EXPECT_EQ(fills[0].qty, 2U);
    EXPECT_EQ(rig.stats().cross_fills, k1);
    EXPECT_TRUE(rig.clean());
  }
}

TYPED_TEST(CrossingRest, ToldNotToShareEachOrderIsCreditedTheWholeOfIt) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(60, Side::kAsk, px(29000, 2), 3).last();

  const auto run = [&](bool share) {
    QueueReplayConfig config = crediting_crossings();
    config.orders_share_queue = share;
    QueueRig<TypeParam> rig{s, config};
    rig.submit(limit_order(1, Side::kBid, ticks(29000, 2), 2, joins));
    rig.submit(limit_order(2, Side::kBid, ticks(29000, 2), 2, joins));
    const std::vector<Fill> fills = rig.run();
    EXPECT_TRUE(rig.clean());
    return fills;
  };

  const std::vector<Fill> shared = run(true);
  ASSERT_EQ(shared.size(), std::size_t{2});
  EXPECT_EQ(shared[0].qty, 2U);
  EXPECT_EQ(shared[1].qty, 1U);

  const std::vector<Fill> alone = run(false);
  ASSERT_EQ(alone.size(), std::size_t{2});
  EXPECT_EQ(alone[0].qty, 2U);
  EXPECT_EQ(alone[1].qty, 2U);
}

TYPED_TEST(CrossingRest, AnOrderRestingOnUsWithoutTradingFillsNothingUnlessTheEngineIsToldTo) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(60, Side::kAsk, px(29000, 2), 2).last();
  s.trade(Side::kAsk, px(29000), 1).fill(1, Side::kBid, px(29000), 1);
  s.modify(1, Side::kBid, px(29000), 4).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 2), 5, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 1U);
  EXPECT_EQ(fills[0].reason, FillReason::kLimitThrough);
  EXPECT_EQ(rig.stats().cross_fills, k0);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(SharedQueue, TwoOrdersAtOnePriceDrawOnOnePrintOldestFirst) {
  StreamBuilder s = one_bid();
  const std::int64_t first = before_next(s);
  s.add(60, Side::kAsk, px(29002), 1).last();
  const std::int64_t second = before_next(s);
  s.add(3, Side::kBid, px(29000), 10).last();
  s.trade(Side::kAsk, px(29000), 8)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(3, Side::kBid, px(29000), 3);
  s.cancel(1, Side::kBid, px(29000), 5).modify(3, Side::kBid, px(29000), 7).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(2, Side::kBid, ticks(29000), 2, second));
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 2, first));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].order_id, OrderId{1});
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_EQ(fills[1].order_id, OrderId{2});
  EXPECT_EQ(fills[1].qty, 1U);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(SharedQueue, ToldNotToShareEachOrderIsFilledAsIfAlone) {
  StreamBuilder s = one_bid();
  const std::int64_t first = before_next(s);
  s.add(60, Side::kAsk, px(29002), 1).last();
  const std::int64_t second = before_next(s);
  s.add(3, Side::kBid, px(29000), 10).last();
  s.trade(Side::kAsk, px(29000), 8)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(3, Side::kBid, px(29000), 3);
  s.cancel(1, Side::kBid, px(29000), 5).modify(3, Side::kBid, px(29000), 7).last();

  QueueReplayConfig config = queue_config();
  config.orders_share_queue = false;
  QueueRig<TypeParam> rig{s, config};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 2, first));
  rig.submit(limit_order(2, Side::kBid, ticks(29000), 2, second));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_EQ(fills[1].qty, 2U);
  EXPECT_TRUE(rig.clean());
}

StreamBuilder a_seller_sweeps_two_levels() {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 2).add(2, Side::kBid, px(28999, 3), 3);
  s.add(50, Side::kAsk, px(29001), 9).last();
  s.add(3, Side::kBid, px(29000), 2).last();
  s.trade(Side::kAsk, px(29000), 4)
      .fill(1, Side::kBid, px(29000), 2)
      .fill(3, Side::kBid, px(29000), 2);
  s.trade(Side::kAsk, px(28999, 3), 3).fill(2, Side::kBid, px(28999, 3), 3);
  s.cancel(1, Side::kBid, px(29000), 2).cancel(3, Side::kBid, px(29000), 2);
  s.cancel(2, Side::kBid, px(28999, 3), 3).last();
  return s;
}

// Five of the seven go to our higher bid and two to order 1, which is then
// still owed lots ahead of our lower bid.
TYPED_TEST(SharedQueue, WhatOneOfOursTookIsStillOwedToTheOrdersItWasTakenFrom) {
  const StreamBuilder s = a_seller_sweeps_two_levels();

  const auto run = [&](bool share, std::uint32_t above) {
    QueueReplayConfig config = queue_config();
    config.orders_share_queue = share;
    QueueRig<TypeParam> rig{s, config};
    const std::int64_t joins = venue(rig.records()[3]) - 1;
    rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), above, joins));
    rig.submit(limit_order(2, Side::kBid, ticks(29000), 5, joins));
    const std::vector<Fill> fills = rig.run();
    EXPECT_TRUE(rig.clean());
    return fills;
  };

  const std::vector<Fill> shared = run(true, 5);
  ASSERT_EQ(shared.size(), std::size_t{2});
  EXPECT_EQ(shared[0].order_id, OrderId{1});
  EXPECT_EQ(shared[0].qty, 4U);
  EXPECT_EQ(shared[1].order_id, OrderId{1});
  EXPECT_EQ(shared[1].qty, 1U);

  // Four above, two to order 1, and the last to our lower bid.
  const std::vector<Fill> smaller = run(true, 4);
  ASSERT_EQ(smaller.size(), std::size_t{2});
  EXPECT_EQ(smaller[0].order_id, OrderId{1});
  EXPECT_EQ(smaller[0].qty, 4U);
  EXPECT_EQ(smaller[1].order_id, OrderId{2});
  EXPECT_EQ(smaller[1].qty, 1U);
  EXPECT_EQ(smaller[1].reason, FillReason::kLimitThrough);

  // Alone: two lots past it at its price and three below.
  const std::vector<Fill> alone = run(false, 5);
  ASSERT_EQ(alone.size(), std::size_t{4});
  EXPECT_EQ(alone[1].order_id, OrderId{2});
  EXPECT_EQ(alone[1].qty, 2U);
  EXPECT_EQ(alone[3].order_id, OrderId{2});
  EXPECT_EQ(alone[3].qty, 3U);
}

// The lot left over is our lower bid's whether or not the higher one was sent,
// unless the two share: then it is owed to order 1.
TYPED_TEST(SharedQueue, ToldNotToShareAnOrderIsFilledTheSameWhateverElseWasSent) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5).add(50, Side::kAsk, px(29002), 9).last();
  const std::int64_t joins = before_next(s);
  s.add(60, Side::kAsk, px(29000, 1), 6).last();
  s.trade(Side::kAsk, px(29000), 5).aggressor(60).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).modify(60, Side::kAsk, px(29000), 1).last();

  const auto lower_bid_filled = [&](bool share, bool beside_another) {
    QueueReplayConfig config = queue_config();
    config.orders_share_queue = share;
    QueueRig<TypeParam> rig{s, config};
    if (beside_another) {
      rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 2, joins));
    }
    rig.submit(limit_order(2, Side::kBid, ticks(29000), 2, joins));
    (void)rig.run();
    EXPECT_TRUE(rig.clean());
    return rig.order(2).filled;
  };

  EXPECT_EQ(lower_bid_filled(false, false), 1U);
  EXPECT_EQ(lower_bid_filled(false, true), 1U);
  EXPECT_EQ(lower_bid_filled(true, false), 1U);
  EXPECT_EQ(lower_bid_filled(true, true), 0U);
}

TYPED_TEST(SharedQueue, AnOrderMovedFromOneOfOursOntoAnotherIsOfferedToEachOnlyWhenTheyDoNotShare) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(60, Side::kAsk, px(29000, 2), 2).last();
  s.modify(60, Side::kAsk, px(29000, 1), 2).last();

  const auto run = [&](bool share) {
    QueueReplayConfig config = crediting_crossings();
    config.orders_share_queue = share;
    QueueRig<TypeParam> rig{s, config};
    rig.submit(limit_order(1, Side::kBid, ticks(29000, 2), 5, joins));
    rig.submit(limit_order(2, Side::kBid, ticks(29000, 1), 5, joins));
    const std::vector<Fill> fills = rig.run();
    EXPECT_TRUE(rig.clean());
    return fills;
  };

  const std::vector<Fill> shared = run(true);
  ASSERT_EQ(shared.size(), std::size_t{1});
  EXPECT_EQ(shared[0].order_id, OrderId{1});
  EXPECT_EQ(shared[0].qty, 2U);

  const std::vector<Fill> alone = run(false);
  ASSERT_EQ(alone.size(), std::size_t{2});
  EXPECT_EQ(alone[0].order_id, OrderId{1});
  EXPECT_EQ(alone[1].order_id, OrderId{2});
  EXPECT_EQ(alone[1].qty, 2U);
}

TYPED_TEST(SharedQueue, WhatWasOwedInOneEventIsNotCarriedIntoTheNext) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 2).add(50, Side::kAsk, px(29001), 9).last();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 6).last();
  s.trade(Side::kAsk, px(29000), 4)
      .fill(1, Side::kBid, px(29000), 2)
      .fill(3, Side::kBid, px(29000), 2);
  s.cancel(1, Side::kBid, px(29000), 2).modify(3, Side::kBid, px(29000), 4).last();
  s.trade(Side::kAsk, px(29000), 3).fill(3, Side::kBid, px(29000), 3);
  s.modify(3, Side::kBid, px(29000), 1).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 4, joins));
  rig.submit(limit_order(2, Side::kBid, ticks(29000), 5, joins));
  const std::vector<Fill> fills = rig.run();

  // Order 1 was owed two but is gone from the recorded book, so the second
  // seller's three reach us whole.
  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].order_id, OrderId{1});
  EXPECT_EQ(fills[0].qty, 4U);
  EXPECT_EQ(fills[1].order_id, OrderId{2});
  EXPECT_EQ(fills[1].qty, 3U);
  EXPECT_TRUE(rig.clean());
}

// The seller's six go five to our higher bid and one to order 1.
TYPED_TEST(SharedQueue, WhatAnAggressorHadLeftGoesFirstToTheOrdersOursWereFilledBefore) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 2).add(50, Side::kAsk, px(29001), 9).last();
  const std::int64_t joins = before_next(s);
  s.trade(Side::kAsk, px(29000), 2).aggressor(60).fill(1, Side::kBid, px(29000), 2);
  s.cancel(1, Side::kBid, px(29000), 2).add(60, Side::kAsk, px(29000), 4).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 5, joins));
  rig.submit(limit_order(2, Side::kBid, ticks(29000), 5, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].order_id, OrderId{1});
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_EQ(fills[0].reason, FillReason::kLimitThrough);
  EXPECT_EQ(fills[1].order_id, OrderId{1});
  EXPECT_EQ(fills[1].qty, 3U);
  EXPECT_EQ(fills[1].reason, FillReason::kAggressorRested);
  EXPECT_EQ(rig.order(2).filled, 0U);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Attribution, TheAggressorsOwnFillIsNoOnesQueue) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5).add(9, Side::kAsk, px(29001), 6).last();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  // Order 9, an ask, is moved down into the bids. The venue names it on the
  // print and again on a fill.
  s.trade(Side::kAsk, px(29000), 6).aggressor(9).fill(9, Side::kAsk, px(29000), 6);
  s.fill(1, Side::kBid, px(29000), 5).fill(3, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).modify(3, Side::kBid, px(29000), 3);
  s.cancel(9, Side::kAsk, px(29001), 6).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 2, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 1U);
  EXPECT_EQ(rig.stats().aggressor_fills, k1);
  EXPECT_EQ(rig.stats().prints_on_both_sides, k0);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Attribution, AFillThatNamesNoSideTakesItsOrders) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  s.trade(Side::kAsk, px(29000), 6).fill(1, Side::kNone, px(29000), 5);
  s.fill(3, Side::kNone, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).modify(3, Side::kBid, px(29000), 3).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 2, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 1U);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Attribution, AFillOnAnOrderTheBookNeverSawIsCountedAsAhead) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  s.trade(Side::kAsk, px(29000), 6)
      .fill(999, Side::kBid, px(29000), 5)
      .fill(3, Side::kBid, px(29000), 1);
  s.modify(3, Side::kBid, px(29000), 3).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 2, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 1U);
  EXPECT_EQ(rig.stats().fills_on_unknown_orders, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Attribution, APrintWithFillsOnBothSidesReachesNothing) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5).add(50, Side::kAsk, px(29000, 2), 9).last();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  s.trade(Side::kNone, px(29000), 6)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(3, Side::kBid, px(29000), 1);
  s.fill(50, Side::kAsk, px(29000), 6);
  s.cancel(1, Side::kBid, px(29000), 5).modify(3, Side::kBid, px(29000), 3);
  s.modify(50, Side::kAsk, px(29000, 2), 3).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 2, joins));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.stats().prints_on_both_sides, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Attribution, APrintLargerThanItsFillsReachesUsWithTheDifference) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  // Two of the seven met liquidity the feed does not carry.
  s.trade(Side::kAsk, px(29000), 7).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 3, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 2U);
  EXPECT_EQ(rig.stats().unattributed_lots, std::uint64_t{2});
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Attribution, APrintWithNoFillAtAllIsLeftOutAndCounted) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.trade(Side::kAsk, px(29000), 7).none();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 3, joins));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.stats().prints_without_fills, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Attribution, AModifyThatChangesNothingTheFeedShowsIsCounted) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.modify(1, Side::kBid, px(29000), 5).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 3, joins));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.stats().unchanged_modifies, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Arrival, AnEventAtTheArrivalInstantIsTooEarlyAndTheNextIsNot) {
  StreamBuilder s = one_bid();
  const auto arrives = static_cast<std::int64_t>(s.next_ts_event());
  s.trade(Side::kAsk, px(29000), 5).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).last();
  s.add(3, Side::kBid, px(28999, 3), 5).last();
  s.trade(Side::kAsk, px(28999, 3), 5).fill(3, Side::kBid, px(28999, 3), 5);
  s.cancel(3, Side::kBid, px(28999, 3), 5).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 1, arrives));
  rig.submit(limit_order(2, Side::kBid, ticks(29000, 1), 1, arrives - 1));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].order_id, OrderId{2});
  EXPECT_EQ(fills[0].ts_event, arrives);
  EXPECT_EQ(fills[1].order_id, OrderId{1});
  EXPECT_GT(fills[1].ts_event, arrives);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Arrival, TheBookItFindsIsTheOneBeforeTheEventThatRevealsIt) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).add(4, Side::kBid, px(29000), 6).last();
  s.trade(Side::kAsk, px(29000), 6)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(3, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).modify(3, Side::kBid, px(29000), 3).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 1, joins));
  const std::vector<Fill> fills = rig.run();

  EXPECT_EQ(rig.order(1).queue_ahead_at_arrival, std::uint64_t{5});
  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 1U);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Arrival, AnOrderArmedBehindTheCursorIsAcceptedCountedAndRestsFromTheNextEvent) {
  StreamBuilder s = one_bid();
  s.add(3, Side::kBid, px(28999), 1).last();
  const std::int64_t cursor = before_next(s);
  s.add(4, Side::kBid, px(29000), 6).last();
  s.trade(Side::kAsk, px(29000), 6)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(4, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).modify(4, Side::kBid, px(29000), 5).last();

  QueueRig<TypeParam> rig{s};
  EXPECT_TRUE(rig.run(cursor).empty());
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 1, static_cast<std::int64_t>(kBaseTs)));
  const std::vector<Fill> fills = rig.run();

  EXPECT_EQ(rig.stats().late_arm_orders, k1);
  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(rig.order(1).queue_ahead_at_arrival, std::uint64_t{5});
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Arrival, TheCallerIsShownTheBookTheOrderFound) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000, 1), 4).last();

  QueueRig<TypeParam> rig{s};
  std::vector<std::int64_t> bids_found;
  rig.engine().on_arrival = [&bids_found](OrderId id, const TypeParam& book) {
    EXPECT_EQ(id, OrderId{1});
    bids_found.push_back(book.best_bid(kIid));
  };
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 1, joins));
  (void)rig.run();

  EXPECT_EQ(bids_found, (std::vector<std::int64_t>{px(29000)}));
  EXPECT_EQ(rig.stats().arrivals, k1);
}

TYPED_TEST(Arrival, TheCallerShownThatBookMayOnlyLook) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000, 1), 4).last();
  s.add(4, Side::kBid, px(28999), 1).last();

  QueueRig<TypeParam> rig{s};
  int refused = 0;
  rig.engine().on_arrival = [&rig, &refused, joins](OrderId, const TypeParam&) {
    const auto refuses = [&refused](auto&& act) {
      try {
        act();
      } catch (const ReplayError&) {
        ++refused;
      }
    };
    refuses([&] { rig.engine().submit(stop_order(2, Side::kAsk, ticks(28990), 1, joins)); });
    refuses([&] { rig.engine().cancel(1); });
    refuses([&] { (void)rig.engine().advance_to(kNever); });
  };
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 1, joins));
  (void)rig.run();

  EXPECT_EQ(refused, 3);
  EXPECT_EQ(rig.order(1).status, OrderStatus::kLive);
  EXPECT_EQ(rig.order(1).effective_cancel_ns, kNever);
  EXPECT_THROW((void)rig.order(2), ReplayError);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Arrival, AnOrderSentBehindTheCursorIsStampedNoEarlierThanTheBookThatPricedIt) {
  StreamBuilder s = one_bid();
  const std::int64_t early = before_next(s);
  s.cancel(50, Side::kAsk, px(29001), 9).add(51, Side::kAsk, px(29003), 4).last();
  s.add(4, Side::kBid, px(28999), 1).last();

  QueueRig<TypeParam> rig{s};
  const MboMsg& moved = rig.records()[3];
  EXPECT_TRUE(rig.run(capture(moved)).empty());
  rig.submit(market_order(1, Side::kBid, 1, early));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].price, px(29003));
  EXPECT_EQ(fills[0].ts_event, venue(moved));
  EXPECT_EQ(rig.stats().late_arm_orders, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CancelRace, TheEventBeforeTheCancelLandsFillsAndTheEventAtItDoesNot) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 10).last();
  s.trade(Side::kAsk, px(29000), 6)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(3, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).modify(3, Side::kBid, px(29000), 9).last();
  const auto lands = static_cast<std::int64_t>(s.next_ts_event());
  s.trade(Side::kAsk, px(29000), 2).fill(3, Side::kBid, px(29000), 2);
  s.modify(3, Side::kBid, px(29000), 7).last();

  const std::int64_t cancel_ns = 250'000;
  QueueRig<TypeParam> rig{s, queue_config(0, cancel_ns)};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 5, joins));
  rig.cancel_at(1, lands - cancel_ns);
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 1U);
  EXPECT_EQ(rig.order(1).status, OrderStatus::kCancelled);
  EXPECT_EQ(rig.order(1).remaining, 4U);
  EXPECT_EQ(rig.order(1).effective_cancel_ns, lands);
  EXPECT_EQ(rig.stats().cancels_applied, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CancelRace, AnOrderWithdrawnBeforeItReachesTheVenueNeverRests) {
  StreamBuilder s = one_bid();
  const std::int64_t decided = before_next(s) - 10;
  s.trade(Side::kAsk, px(29000), 5).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).last();

  const std::int64_t entry_ns = 5;
  QueueRig<TypeParam> rig{s, queue_config(entry_ns, 0)};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 1, decided));
  rig.cancel_at(1, decided + 2);

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kCancelled);
  EXPECT_EQ(rig.stats().arrivals, k0);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CancelRace, OnTheCaptureClockACancelBetweenTwoPrintsOfAnEventStopsTheSecond) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(28999), 1).last();
  s.trade(Side::kAsk, px(29000), 1).fill(1, Side::kBid, px(29000), 1);
  s.trade(Side::kAsk, px(29000), 1).fill(1, Side::kBid, px(29000), 1);
  s.modify(1, Side::kBid, px(29000), 3).last();

  QueueReplayConfig config = queue_config();
  config.arrival_clock = ArrivalClock::kCapture;
  QueueRig<TypeParam> rig{s, config};
  const MboMsg& second = rig.records()[5];
  ASSERT_EQ(action_of(second), Action::kTrade);
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 2, joins));
  rig.cancel_at(1, capture(second) - 1);
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 1U);
  EXPECT_LT(fills[0].ts_ns, capture(second));
  EXPECT_EQ(rig.order(1).status, OrderStatus::kCancelled);
  EXPECT_TRUE(rig.clean());
}

StreamBuilder a_buyer_lifts_two_levels() {
  StreamBuilder s = three_asks();
  s.add(3, Side::kBid, px(28999), 1).last();
  s.trade(Side::kBid, px(29000, 1), 10).fill(200, Side::kAsk, px(29000, 1), 10);
  s.trade(Side::kBid, px(29000, 2), 2).fill(201, Side::kAsk, px(29000, 2), 2);
  s.cancel(200, Side::kAsk, px(29000, 1), 10).modify(201, Side::kAsk, px(29000, 2), 5).last();
  return s;
}

TYPED_TEST(CancelRace, OnTheCaptureClockAStopCancelledBeforeAPrintIsNotElectedByIt) {
  QueueReplayConfig config = queue_config();
  config.arrival_clock = ArrivalClock::kCapture;
  QueueRig<TypeParam> rig{a_buyer_lifts_two_levels(), config};
  const MboMsg& second = rig.records()[7];
  ASSERT_EQ(action_of(second), Action::kTrade);
  rig.submit(stop_order(1, Side::kBid, ticks(29000, 2), 1, capture(rig.records()[3])));
  rig.cancel_at(1, capture(second) - 1);

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.stats().elections, k0);
  EXPECT_EQ(rig.order(1).status, OrderStatus::kCancelled);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CancelRace, OnTheCaptureClockAStopElectedBeforeItsCancelIsNotFilledAfterIt) {
  QueueReplayConfig config = queue_config();
  config.arrival_clock = ArrivalClock::kCapture;
  QueueRig<TypeParam> rig{a_buyer_lifts_two_levels(), config};
  rig.submit(stop_order(1, Side::kBid, ticks(29000, 1), 1, capture(rig.records()[3])));
  rig.cancel_at(1, capture(rig.records()[7]) - 1);

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.stats().elections, k1);
  EXPECT_EQ(rig.order(1).status, OrderStatus::kCancelled);
  EXPECT_TRUE(rig.clean());
}

// Of the seven, four went to our higher bid before its cancel and two to
// order 1.
TYPED_TEST(CancelRace, OnTheCaptureClockWhatAnOrderTookBeforeItsCancelIsStillTaken) {
  QueueReplayConfig config = queue_config();
  config.arrival_clock = ArrivalClock::kCapture;
  QueueRig<TypeParam> rig{a_seller_sweeps_two_levels(), config};
  const MboMsg& second = rig.records()[7];
  ASSERT_EQ(action_of(second), Action::kTrade);
  const std::int64_t joins = capture(rig.records()[2]);
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 5, joins));
  rig.submit(limit_order(2, Side::kBid, ticks(29000), 5, joins));
  rig.cancel_at(1, capture(second) - 1);
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].order_id, OrderId{1});
  EXPECT_EQ(fills[0].qty, 4U);
  EXPECT_EQ(fills[1].order_id, OrderId{2});
  EXPECT_EQ(fills[1].qty, 1U);
  EXPECT_EQ(rig.order(1).status, OrderStatus::kCancelled);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(CancelRace, OnTheCaptureClockACancelBeforeTheRecordThatRevealsAnArrivalStopsItsTake) {
  StreamBuilder s = one_bid();
  const auto next_event = static_cast<std::int64_t>(s.next_ts_event());
  s.add(3, Side::kBid, px(28999), 1).last();

  for (const ArrivalClock clock : {ArrivalClock::kVenue, ArrivalClock::kCapture}) {
    QueueReplayConfig config = queue_config();
    config.arrival_clock = clock;
    QueueRig<TypeParam> rig{s, config};
    rig.submit(limit_order(1, Side::kBid, ticks(29001), 2, next_event - 100));
    rig.cancel_at(1, next_event - 50);
    const std::vector<Fill> fills = rig.run();

    const bool on_venue_clock = clock == ArrivalClock::kVenue;
    EXPECT_EQ(fills.size(), on_venue_clock ? std::size_t{1} : std::size_t{0});
    EXPECT_EQ(rig.order(1).status, on_venue_clock ? OrderStatus::kFilled : OrderStatus::kCancelled);
    EXPECT_EQ(rig.stats().arrivals, k1);
    EXPECT_TRUE(rig.clean());
  }
}

TYPED_TEST(CancelRace, OnTheCaptureClockACancelBeforeAnAggressorRestsKeepsWhatItHadLeft) {
  QueueReplayConfig config = queue_config();
  config.arrival_clock = ArrivalClock::kCapture;
  QueueRig<TypeParam> rig{a_seller_rests_what_it_had_left(60), config};
  const MboMsg& rested = rig.records().back();
  ASSERT_EQ(action_of(rested), Action::kAdd);
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 6, capture(rig.records()[1])));
  rig.cancel_at(1, capture(rested) - 1);

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.stats().remainder_fills, k0);
  EXPECT_EQ(rig.order(1).status, OrderStatus::kCancelled);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Depth, AMarketableLimitTakesTheLevelsItCrossesAndRestsWhatIsLeft) {
  StreamBuilder s = three_asks();
  const std::int64_t arrives = before_next(s);
  s.add(3, Side::kBid, px(28999, 3), 1).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 2), 20, arrives));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  const MboMsg& reveals = rig.records()[4];
  EXPECT_EQ(fills[0].qty, 10U);
  EXPECT_EQ(fills[0].price, px(29000, 1));
  EXPECT_EQ(fills[0].walk_level, 1U);
  EXPECT_EQ(fills[0].print_size, 10U);
  EXPECT_EQ(fills[0].aggressor, Side::kBid);
  EXPECT_EQ(fills[0].reason, FillReason::kMarketableLimit);
  EXPECT_EQ(fills[0].ts_event, arrives);
  EXPECT_EQ(fills[0].ts_ns, capture(reveals));
  EXPECT_EQ(fills[1].qty, 7U);
  EXPECT_EQ(fills[1].price, px(29000, 2));
  EXPECT_EQ(fills[1].walk_level, 2U);

  const OrderView resting = rig.order(1);
  EXPECT_EQ(resting.status, OrderStatus::kLive);
  EXPECT_EQ(resting.remaining, 3U);
  EXPECT_EQ(resting.levels_walked, 2U);
  EXPECT_EQ(resting.queue_ahead_at_arrival, k0);
  EXPECT_EQ(rig.stats().walk_fills, std::uint64_t{2});
  EXPECT_EQ(rig.stats().walked_qty, std::uint64_t{17});
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Depth, WhatAMarketableLimitLeftRestsAtTheFrontOfItsPrice) {
  StreamBuilder s = three_asks();
  const std::int64_t arrives = before_next(s);
  s.add(3, Side::kBid, px(29000, 2), 6).last();
  s.trade(Side::kAsk, px(29000, 2), 2).fill(3, Side::kBid, px(29000, 2), 2);
  s.modify(3, Side::kBid, px(29000, 2), 4).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 2), 19, arrives));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{3});
  EXPECT_EQ(fills[2].qty, 2U);
  EXPECT_EQ(fills[2].reason, FillReason::kQueueReached);
  EXPECT_EQ(rig.order(1).status, OrderStatus::kFilled);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Depth, WhatWasRestingWhenWeCrossedIsNeverCreditedAgain) {
  StreamBuilder s = three_asks();
  const std::int64_t arrives = before_next(s);
  s.add(3, Side::kBid, px(28999, 3), 1).last();
  s.modify(201, Side::kAsk, px(29000, 2), 9).last();

  QueueRig<TypeParam> rig{s, crediting_crossings()};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 2), 20, arrives));
  const std::vector<Fill> fills = rig.run();

  EXPECT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(rig.order(1).remaining, 3U);
  EXPECT_EQ(rig.stats().cross_fills, k0);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Depth, ALevelHoldingNoLotsIsWalkedPastWithoutAFill) {
  StreamBuilder s = one_bid();
  s.add(60, Side::kAsk, px(29000, 2), 0).last();
  const std::int64_t arrives = before_next(s);
  s.add(3, Side::kBid, px(28999), 1).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29001), 3, arrives));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 3U);
  EXPECT_EQ(fills[0].price, px(29001));
  EXPECT_EQ(fills[0].walk_level, 1U);
  EXPECT_EQ(rig.order(1).status, OrderStatus::kFilled);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Depth, AMarketOrderStopsAtItsProtectionAndRestsThere) {
  StreamBuilder s = three_asks();
  const std::int64_t arrives = before_next(s);
  s.add(3, Side::kBid, px(28999, 3), 1).last();

  QueueReplayConfig config = queue_config();
  config.protection = ProtectionBand{1};
  QueueRig<TypeParam> rig{s, config};
  rig.submit(market_order(1, Side::kBid, 30, arrives));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].reason, FillReason::kMarket);
  EXPECT_EQ(fills[0].price, px(29000, 1));
  EXPECT_EQ(fills[1].price, px(29000, 2));
  EXPECT_EQ(rig.order(1).status, OrderStatus::kLive);
  EXPECT_EQ(rig.order(1).remaining, 13U);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Depth, AMarketSellWalksTheBidsDownward) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5).add(2, Side::kBid, px(28999, 3), 6);
  s.add(50, Side::kAsk, px(29001), 9).last();
  const std::int64_t arrives = before_next(s);
  s.add(3, Side::kBid, px(28999), 1).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(market_order(1, Side::kAsk, 8, arrives));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].qty, 5U);
  EXPECT_EQ(fills[0].price, px(29000));
  EXPECT_EQ(fills[1].qty, 3U);
  EXPECT_EQ(fills[1].price, px(28999, 3));
  EXPECT_EQ(fills[1].aggressor, Side::kAsk);
  EXPECT_EQ(rig.order(1).status, OrderStatus::kFilled);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Depth, AMarketOrderWithNothingToTradeAgainstIsRefused) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5).last();
  const std::int64_t arrives = before_next(s);
  s.add(3, Side::kBid, px(28999, 3), 1).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(market_order(1, Side::kBid, 3, arrives));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kRejected);
  EXPECT_EQ(rig.stats().market_rejects, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Depth, TwoOrdersSentTogetherAreEachFilledFromTheSameLots) {
  StreamBuilder s = three_asks();
  const std::int64_t arrives = before_next(s);
  s.add(3, Side::kBid, px(28999, 3), 1).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 10, arrives));
  rig.submit(limit_order(2, Side::kBid, ticks(29000, 1), 10, arrives));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].qty, 10U);
  EXPECT_EQ(fills[1].qty, 10U);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(StopOrder, ElectedByAPrintItTakesTheBookThatPrintLeftBehind) {
  StreamBuilder s = three_asks();
  const std::int64_t arms = before_next(s);
  s.add(3, Side::kBid, px(28999, 3), 1).last();
  s.trade(Side::kBid, px(29000, 1), 10).fill(200, Side::kAsk, px(29000, 1), 10);
  s.trade(Side::kBid, px(29000, 2), 2).fill(201, Side::kAsk, px(29000, 2), 2);
  s.cancel(200, Side::kAsk, px(29000, 1), 10).modify(201, Side::kAsk, px(29000, 2), 5).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(stop_order(1, Side::kBid, ticks(29000, 2), 6, arms));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  const MboMsg& closes = rig.records().back();
  const MboMsg& electing = rig.records()[7];
  EXPECT_EQ(fills[0].qty, 5U);
  EXPECT_EQ(fills[0].price, px(29000, 2));
  EXPECT_EQ(fills[0].reason, FillReason::kStopElected);
  EXPECT_EQ(fills[0].walk_level, 1U);
  EXPECT_EQ(fills[0].ts_ns, capture(closes));
  EXPECT_EQ(fills[0].ts_event, venue(closes));
  EXPECT_EQ(fills[1].qty, 1U);
  EXPECT_EQ(fills[1].price, px(29000, 3));
  EXPECT_EQ(rig.order(1).status, OrderStatus::kFilled);
  EXPECT_EQ(rig.order(1).elected_ns, capture(electing));
  EXPECT_EQ(rig.order(1).elected_ts_event, venue(electing));
  EXPECT_EQ(rig.stats().elections, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(StopOrder, ASellStopTakesTheBidsItsElectingPrintLeftBehind) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 3)
      .add(2, Side::kBid, px(28999, 3), 4)
      .add(3, Side::kBid, px(28999, 2), 6);
  s.add(50, Side::kAsk, px(29001), 9).last();
  const std::int64_t arms = before_next(s);
  s.add(4, Side::kBid, px(28990), 1).last();
  s.trade(Side::kAsk, px(29000), 3).fill(1, Side::kBid, px(29000), 3);
  s.cancel(1, Side::kBid, px(29000), 3).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(stop_order(1, Side::kAsk, ticks(29000), 5, arms));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{2});
  EXPECT_EQ(fills[0].qty, 4U);
  EXPECT_EQ(fills[0].price, px(28999, 3));
  EXPECT_EQ(fills[0].aggressor, Side::kAsk);
  EXPECT_EQ(fills[0].reason, FillReason::kStopElected);
  EXPECT_EQ(fills[1].qty, 1U);
  EXPECT_EQ(fills[1].price, px(28999, 2));
  EXPECT_EQ(rig.order(1).status, OrderStatus::kFilled);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(StopOrder, AnElectedStopTradesNoFurtherThanItsProtectionAndRestsThere) {
  StreamBuilder s = three_asks();
  const std::int64_t arms = before_next(s);
  s.add(3, Side::kBid, px(28999, 3), 1).last();
  s.trade(Side::kBid, px(29000, 1), 10).fill(200, Side::kAsk, px(29000, 1), 10);
  s.cancel(200, Side::kAsk, px(29000, 1), 10).last();

  QueueReplayConfig config = queue_config();
  config.protection = ProtectionBand{1};
  QueueRig<TypeParam> rig{s, config};
  rig.submit(stop_order(1, Side::kBid, ticks(29000, 1), 12, arms));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 7U);
  EXPECT_EQ(fills[0].price, px(29000, 2));
  EXPECT_EQ(rig.order(1).status, OrderStatus::kElected);
  EXPECT_EQ(rig.order(1).remaining, 5U);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(StopOrder, AStopLimitElectedBelowTheMarketRestsAtItsCap) {
  StreamBuilder s = three_asks();
  const std::int64_t arms = before_next(s);
  s.add(3, Side::kBid, px(28999, 3), 1).last();
  s.trade(Side::kBid, px(29000, 1), 10).fill(200, Side::kAsk, px(29000, 1), 10);
  s.cancel(200, Side::kAsk, px(29000, 1), 10).last();
  s.trade(Side::kAsk, px(29000), 5).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(stop_limit_order(1, Side::kBid, ticks(29000, 1), ticks(29000, 1), 4, arms));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 4U);
  EXPECT_EQ(fills[0].price, px(29000, 1));
  EXPECT_EQ(fills[0].reason, FillReason::kStopLimitThrough);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(StopOrder, AStopLimitElectedIntoTheMarketTakesWhatItsCapCrosses) {
  StreamBuilder s = three_asks();
  const std::int64_t arms = before_next(s);
  s.add(3, Side::kBid, px(28999, 3), 1).last();
  s.trade(Side::kBid, px(29000, 1), 4).fill(200, Side::kAsk, px(29000, 1), 4);
  s.modify(200, Side::kAsk, px(29000, 1), 6).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(stop_limit_order(1, Side::kBid, ticks(29000, 1), ticks(29000, 1), 9, arms));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 6U);
  EXPECT_EQ(fills[0].price, px(29000, 1));
  EXPECT_EQ(fills[0].reason, FillReason::kMarketableLimit);
  EXPECT_EQ(rig.order(1).remaining, 3U);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(StopOrder, WhoseTriggerTheLastPrintAlreadyReachedIsRefusedOnArrival) {
  StreamBuilder s = three_asks();
  s.trade(Side::kBid, px(29000, 1), 4).fill(200, Side::kAsk, px(29000, 1), 4);
  s.modify(200, Side::kAsk, px(29000, 1), 6).last();
  const std::int64_t arms = before_next(s);
  s.add(3, Side::kBid, px(28999, 3), 1).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(stop_order(1, Side::kBid, ticks(29000, 1), 2, arms));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kRejected);
  EXPECT_EQ(rig.stats().stop_entry_rejects, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(StopOrder, APrintBeforeItArmedDoesNotElectIt) {
  StreamBuilder s = three_asks();
  const auto arms = static_cast<std::int64_t>(s.next_ts_event());
  s.trade(Side::kBid, px(29000, 1), 4).fill(200, Side::kAsk, px(29000, 1), 4);
  s.modify(200, Side::kAsk, px(29000, 1), 6).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(stop_order(1, Side::kBid, ticks(29000, 2), 2, arms));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.stats().elections, k0);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(StopOrder, APrintWithNoPriceOrNoSizeElectsNothingAndReachesNoOrder) {
  StreamBuilder s = one_bid();
  const std::int64_t before = before_next(s);
  s.trade(Side::kBid, kUndefPrice, 1).last();
  s.trade(Side::kBid, px(29005), 0).last();
  const std::int64_t after = before_next(s);
  s.add(3, Side::kBid, px(28999), 1).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(stop_order(1, Side::kBid, ticks(29002), 1, before));
  rig.submit(limit_order(2, Side::kAsk, ticks(29003), 1, before));
  // A stop is also held against the last trade when it arrives.
  rig.submit(stop_order(3, Side::kBid, ticks(29002), 1, after));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kLive);
  EXPECT_EQ(rig.order(2).status, OrderStatus::kLive);
  EXPECT_EQ(rig.order(3).status, OrderStatus::kLive);
  EXPECT_EQ(rig.stats().elections, k0);
  EXPECT_EQ(rig.stats().prints, k0);
  EXPECT_EQ(rig.stats().unusable_prints, std::uint64_t{2});
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Session, AnOrderArrivingWhileTheInstrumentIsNotTradingIsRefused) {
  StreamBuilder s = one_bid();
  const std::int64_t arrives = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();

  QueueReplayConfig config = queue_config();
  config.trading_at_start = false;
  QueueRig<TypeParam> rig{s, config};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 1, arrives));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kRejected);
  EXPECT_EQ(rig.stats().session_rejects, k1);
  EXPECT_EQ(rig.stats().events, k0);
  EXPECT_EQ(rig.engine().status_records(), std::size_t{0});
  EXPECT_TRUE(rig.clean());
}

// The halt and the event that trips it carry one instant.
TYPED_TEST(Session, TheEventThatTripsAHaltStillFillsAndTheNextFindsTheOrderGone) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  const std::uint64_t halted = s.next_ts_event();
  s.trade(Side::kAsk, px(29000), 6)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(3, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).modify(3, Side::kBid, px(29000), 3).last();
  s.trade(Side::kAsk, px(29000), 3).fill(3, Side::kBid, px(29000), 3);
  s.cancel(3, Side::kBid, px(29000), 3).last();

  QueueReplayConfig config = queue_config();
  config.trading_at_start = false;
  QueueRig<TypeParam> rig{s,
                          config,
                          {status(kIid, kStatusActionTrading, kTriStateYes, kTriStateYes, kBaseTs),
                           status(kIid, kStatusActionPreOpen, kTriStateNo, kTriStateYes, halted)}};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 2, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].qty, 1U);
  EXPECT_EQ(fills[0].ts_event, static_cast<std::int64_t>(halted));
  EXPECT_EQ(rig.order(1).status, OrderStatus::kVoided);
  EXPECT_EQ(rig.order(1).remaining, 1U);
  EXPECT_EQ(rig.stats().session_voids, k1);
  EXPECT_EQ(rig.engine().status_records(), std::size_t{2});
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Session, AnArmedStopIsDroppedWithTheSessionToo) {
  StreamBuilder s = three_asks();
  const std::int64_t arms = before_next(s);
  s.add(3, Side::kBid, px(28999, 3), 1).last();
  const std::uint64_t closed = s.next_ts_event() - 1;
  s.trade(Side::kBid, px(29000, 1), 4).fill(200, Side::kAsk, px(29000, 1), 4);
  s.modify(200, Side::kAsk, px(29000, 1), 6).last();

  QueueRig<TypeParam> rig{
      s, queue_config(), {status(kIid, kStatusActionClose, kTriStateNo, kTriStateNo, closed)}};
  rig.submit(stop_order(1, Side::kBid, ticks(29000, 1), 2, arms));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kVoided);
  EXPECT_EQ(rig.stats().elections, k0);
  EXPECT_EQ(rig.stats().session_voids, k1);
  EXPECT_TRUE(rig.clean());
}

struct OpeningUncross {
  StreamBuilder stream;
  std::uint64_t opens = 0;

  OpeningUncross() {
    stream.add(1, Side::kBid, px(29001), 5).add(2, Side::kBid, px(28999), 3);
    stream.add(50, Side::kAsk, px(29000), 5).add(51, Side::kAsk, px(29002), 3).last();
    opens = stream.next_ts_event();
    stream.trade(Side::kNone, px(29000, 2), 5).fill(1, Side::kNone, px(29000, 2), 5);
    stream.fill(50, Side::kNone, px(29000, 2), 5);
    stream.cancel(1, Side::kBid, px(29001), 5).cancel(50, Side::kAsk, px(29000), 5).last();
    stream.add(3, Side::kBid, px(28999), 2).last();
  }

  [[nodiscard]] std::vector<StatusMsg> statuses() const {
    return {status(kIid, kStatusActionTrading, kTriStateYes, kTriStateYes, opens)};
  }
};

// The status that opens trading carries the instant of the uncross it admits.
TYPED_TEST(Session, TheOpeningUncrossReachesNoOrder) {
  const OpeningUncross scene;
  QueueReplayConfig config = queue_config();
  config.trading_at_start = false;
  QueueRig<TypeParam> rig{scene.stream, config, scene.statuses()};
  const auto opens = static_cast<std::int64_t>(scene.opens);
  rig.submit(limit_order(1, Side::kBid, ticks(29001), 1, opens));
  rig.submit(limit_order(2, Side::kBid, ticks(29001), 1, opens - 1));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kLive);
  EXPECT_EQ(rig.order(2).status, OrderStatus::kRejected);
  EXPECT_EQ(rig.stats().events, k1);
  EXPECT_EQ(rig.stats().prints, k0);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Session, AnOrderBeforeTheOpenIsRefusedOnEitherClock) {
  const OpeningUncross scene;
  for (const ArrivalClock clock : {ArrivalClock::kVenue, ArrivalClock::kCapture}) {
    QueueReplayConfig config = queue_config();
    config.trading_at_start = false;
    config.arrival_clock = clock;
    QueueRig<TypeParam> rig{scene.stream, config, scene.statuses()};
    rig.submit(
        limit_order(1, Side::kBid, ticks(29001), 1, static_cast<std::int64_t>(scene.opens) - 1));

    EXPECT_TRUE(rig.run().empty());
    EXPECT_EQ(rig.order(1).status, OrderStatus::kRejected);
    EXPECT_EQ(rig.stats().session_rejects, k1);
    EXPECT_TRUE(rig.clean());
  }
}

TYPED_TEST(Session, AnOrderThatArrivedBeforeTheCloseTradesOnEitherClock) {
  StreamBuilder s = one_bid();
  const std::uint64_t closes = s.next_ts_event() - 10;
  s.add(3, Side::kBid, px(28999), 1).last();

  for (const ArrivalClock clock : {ArrivalClock::kVenue, ArrivalClock::kCapture}) {
    QueueReplayConfig config = queue_config();
    config.arrival_clock = clock;
    QueueRig<TypeParam> rig{
        s, config, {status(kIid, kStatusActionClose, kTriStateNo, kTriStateNo, closes)}};
    rig.submit(
        limit_order(1, Side::kBid, ticks(29001), 12, static_cast<std::int64_t>(closes) - 10));
    const std::vector<Fill> fills = rig.run();

    ASSERT_EQ(fills.size(), std::size_t{1});
    EXPECT_EQ(fills[0].qty, 9U);
    EXPECT_EQ(fills[0].reason, FillReason::kMarketableLimit);
    EXPECT_EQ(rig.order(1).status, OrderStatus::kVoided);
    EXPECT_EQ(rig.order(1).remaining, 3U);
    EXPECT_EQ(rig.stats().session_voids, k1);
    EXPECT_TRUE(rig.clean());
  }
}

TYPED_TEST(Session, AClearOfTheInstrumentsBookVoidsWhatWasWorking) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  s.clear().last();
  s.add(4, Side::kBid, px(29000), 4).add(60, Side::kAsk, px(29001), 2).last();
  s.trade(Side::kAsk, px(29000), 4).fill(4, Side::kBid, px(29000), 4);
  s.cancel(4, Side::kBid, px(29000), 4).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 2, joins));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kVoided);
  EXPECT_EQ(rig.stats().clear_voids, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Session, AnOrderThatArrivedJustBeforeAClearGoesWithTheBook) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.clear_now().add(4, Side::kBid, px(29000), 4).add(60, Side::kAsk, px(29001), 2).last();
  s.trade(Side::kAsk, px(29000), 4).fill(4, Side::kBid, px(29000), 4);
  s.cancel(4, Side::kBid, px(29000), 4).last();
  s.trade(Side::kAsk, px(28999), 1);
  s.none();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 2, joins));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kVoided);
  EXPECT_EQ(rig.stats().arrivals, k1);
  EXPECT_EQ(rig.stats().clear_voids, k1);
  EXPECT_TRUE(rig.clean());
}

// Order 60 sold in the broken event, so when it rests in the next one it is no
// aggressor.
TYPED_TEST(Session, ASnapshotEndsTheEventTheDataBrokeOff) {
  StreamBuilder s = one_bid();
  const std::int64_t before = before_next(s);
  s.trade(Side::kAsk, px(29000), 2).aggressor(60).fill(1, Side::kBid, px(29000), 2);
  s.clear();
  s.add(4, Side::kBid, px(29000), 4).snapshot();
  s.add(61, Side::kAsk, px(29001), 2).snapshot().last();
  const std::int64_t after = before_next(s);
  s.add(60, Side::kAsk, px(29000, 1), 3).last();
  s.trade(Side::kAsk, px(29000), 5).fill(4, Side::kBid, px(29000), 4);
  s.cancel(4, Side::kBid, px(29000), 4).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 1, before));
  rig.submit(limit_order(2, Side::kBid, ticks(29000), 1, after));
  rig.submit(limit_order(3, Side::kBid, ticks(29000, 1), 1, after));
  const std::vector<Fill> fills = rig.run();

  EXPECT_EQ(rig.order(1).status, OrderStatus::kVoided);
  EXPECT_EQ(rig.order(2).queue_ahead_at_arrival, std::uint64_t{4});
  EXPECT_EQ(rig.stats().unfinished_events, k1);
  EXPECT_EQ(rig.stats().remainder_fills, k0);
  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].order_id, OrderId{3});
  EXPECT_EQ(fills[0].reason, FillReason::kLimitThrough);
  EXPECT_TRUE(rig.clean());
}

/// An order that reaches the venue between a print's stamp and its capture.
struct BetweenTheClocks {
  StreamBuilder stream = one_bid();
  std::int64_t arrives = 0;

  BetweenTheClocks() {
    arrives = static_cast<std::int64_t>(stream.next_ts_event()) + 250;
    stream.trade(Side::kAsk, px(29000), 5).fill(1, Side::kBid, px(29000), 5);
    stream.cancel(1, Side::kBid, px(29000), 5).last();
    stream.add(51, Side::kAsk, px(29002), 1).last();
  }
};

TYPED_TEST(Clock, AnOrderReachingTheVenueAfterAnEventIsNotInItHoweverLateTheNewsCame) {
  const BetweenTheClocks scene;
  QueueRig<TypeParam> rig{scene.stream};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 1, scene.arrives));

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kLive);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Clock, JudgedOnTheCaptureClockTheSameOrderIsFilledByAnEventItMissed) {
  const BetweenTheClocks scene;
  QueueReplayConfig config = queue_config();
  config.arrival_clock = ArrivalClock::kCapture;
  QueueRig<TypeParam> rig{scene.stream, config};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 1, scene.arrives));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_LT(fills[0].ts_event, scene.arrives);
  EXPECT_TRUE(rig.clean()) << "the harness judges this engine on the clock it was told to use";
}

TYPED_TEST(Clock, TheHarnessOnTheVenueClockCatchesAnEngineJudgingOnTheCaptureClock) {
  const BetweenTheClocks scene;
  QueueReplayConfig config = queue_config();
  config.arrival_clock = ArrivalClock::kCapture;
  const std::vector<MboMsg> records = testing::as_events(scene.stream.records());
  TypeParam book = make_book<TypeParam>();
  QueueReplay<TypeParam> engine{book, std::make_unique<MboSpanSource>(records), {}, config};
  ReplayHarness harness{engine, config.latency, {.live_window_on_ts_event = true}};
  harness.submit(limit_order(1, Side::kBid, ticks(29000, 1), 1, scene.arrives));

  EXPECT_EQ(harness.advance_to(kNever).size(), std::size_t{1});
  EXPECT_FALSE(harness.ok());
  EXPECT_EQ(harness.report().causality_violations, k1);
}

TYPED_TEST(Clock, AFillTheVenueMadeBeforeACancelStandsThoughItsCaptureCameAfter) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  const auto traded = static_cast<std::int64_t>(s.next_ts_event());
  s.trade(Side::kAsk, px(29000), 6)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(3, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).modify(3, Side::kBid, px(29000), 3).last();
  const std::int64_t lands = traded + 250;

  const std::vector<MboMsg> records = testing::as_events(s.records());
  const auto run = [&](bool on_venue_clock) {
    TypeParam book = make_book<TypeParam>();
    QueueReplay<TypeParam> engine{
        book, std::make_unique<MboSpanSource>(records), {}, queue_config()};
    ReplayHarness harness{engine, Latency{0, 0, 0}, {.live_window_on_ts_event = on_venue_clock}};
    harness.submit(limit_order(1, Side::kBid, ticks(29000), 2, joins));
    harness.cancel_at(1, lands);
    EXPECT_EQ(harness.advance_to(kNever).size(), std::size_t{1});
    return harness.report();
  };

  // Captured 250 ns after the cancel took effect: a lost race, not a fill
  // outside the order's life.
  EXPECT_TRUE(run(true).ok());
  EXPECT_EQ(run(false).causality_violations, k1);
}

TYPED_TEST(Cursor, AFillIsReportedOnceItsEventHasClosed) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.trade(Side::kAsk, px(29000), 5).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000, 1), 1, joins));
  const std::int64_t printed = capture(rig.first(Action::kTrade));

  EXPECT_TRUE(rig.run(printed).empty());
  const std::vector<Fill> fills = rig.run(printed + 10 * testing::kMs);

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].ts_ns, printed);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Cursor, AnEarlierInstantIsRefusedAndTheSameOneIsEmpty) {
  StreamBuilder s = one_bid();
  QueueRig<TypeParam> rig{s};
  const auto at = static_cast<std::int64_t>(kBaseTs) + 10 * testing::kMs;

  EXPECT_TRUE(rig.run(at).empty());
  EXPECT_TRUE(rig.run(at).empty());
  EXPECT_EQ(rig.engine().now_ns(), at);
  EXPECT_THROW((void)rig.engine().advance_to(at - 1), ReplayError);
  EXPECT_TRUE(rig.engine().exhausted());
}

TYPED_TEST(Cursor, RunningToTheEndOfTimeLandsARealCancelAndSendsNoOrderPastTheData) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  const std::int64_t after = static_cast<std::int64_t>(s.next_ts_event()) + 60 * testing::kMs;

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 1, joins));
  rig.submit(limit_order(2, Side::kBid, ticks(28999), 1, joins));
  rig.submit(market_order(3, Side::kBid, 1, after));
  rig.submit(limit_order(4, Side::kBid, ticks(28998), 1, after));
  rig.cancel_at(1, joins + 30 * testing::kMs);
  rig.cancel_at(4, after + testing::kMs);

  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kCancelled);
  EXPECT_EQ(rig.order(2).status, OrderStatus::kLive);
  EXPECT_EQ(rig.order(3).status, OrderStatus::kPending);
  EXPECT_EQ(rig.order(4).status, OrderStatus::kCancelled);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Cursor, AStreamThatStopsInsideAnEventFillsNothingFromItAndStillLandsCancels) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  const auto sold = static_cast<std::int64_t>(s.next_ts_event());
  s.trade(Side::kAsk, px(28999), 3);

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 1, joins));
  rig.submit(limit_order(2, Side::kBid, ticks(28998), 1, joins));
  // Due inside the event that never finishes.
  rig.submit(market_order(3, Side::kBid, 1, sold));
  rig.cancel_at(2, sold + 10 * testing::kMs);

  EXPECT_TRUE(rig.run(sold + 20 * testing::kMs).empty());
  EXPECT_TRUE(rig.run().empty());
  EXPECT_EQ(rig.order(1).status, OrderStatus::kLive);
  EXPECT_EQ(rig.order(2).status, OrderStatus::kCancelled);
  EXPECT_EQ(rig.order(3).status, OrderStatus::kPending);
  EXPECT_EQ(rig.stats().unfinished_events, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Cursor, ASnapshotIsLoadedAndNeverTradedIn) {
  StreamBuilder s = testing::opening_snapshot();
  const std::int64_t joins = before_next(s);
  s.add(102, Side::kBid, px(29000), 3).last();
  s.trade(Side::kAsk, px(29000), 11)
      .fill(100, Side::kBid, px(29000), 10)
      .fill(102, Side::kBid, px(29000), 1);
  s.cancel(100, Side::kBid, px(29000), 10).modify(102, Side::kBid, px(29000), 2).last();

  QueueRig<TypeParam> rig{s};
  rig.submit(limit_order(1, Side::kBid, ticks(29000), 1, joins));
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(rig.order(1).queue_ahead_at_arrival, std::uint64_t{10});
  EXPECT_EQ(rig.stats().events, std::uint64_t{2});
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Cursor, AStreamOutOfCaptureOrderPoisonsTheEngine) {
  StreamBuilder s = one_bid();
  s.add(3, Side::kBid, px(29000), 4).last();
  std::vector<MboMsg> records = s.records();
  records.back().ts_recv = records.front().ts_recv - 1;
  TypeParam book = make_book<TypeParam>();
  QueueReplay<TypeParam> engine{book, std::make_unique<MboSpanSource>(records), {}, queue_config()};

  EXPECT_THROW((void)engine.advance_to(kNever), ReplayError);
  EXPECT_THROW((void)engine.advance_to(kNever), ReplayError);
  EXPECT_THROW(engine.submit(limit_order(1, Side::kBid, ticks(29000), 1, 0)), ReplayError);
}

TYPED_TEST(Linkage, AFillOnOneMemberOfAGroupReducesItsRestingSibling) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.add(3, Side::kBid, px(29000), 4).last();
  s.trade(Side::kAsk, px(29000), 6)
      .fill(1, Side::kBid, px(29000), 5)
      .fill(3, Side::kBid, px(29000), 1);
  s.cancel(1, Side::kBid, px(29000), 5).modify(3, Side::kBid, px(29000), 3).last();
  s.trade(Side::kBid, px(29001), 9).fill(50, Side::kAsk, px(29001), 9);
  s.cancel(50, Side::kAsk, px(29001), 9).last();

  QueueRig<TypeParam> rig{s};
  Order entry = limit_order(1, Side::kBid, ticks(29000), 3, joins);
  entry.oco_group = 7;
  Order sibling = limit_order(2, Side::kAsk, ticks(29001, 1), 3, joins);
  sibling.oco_group = 7;
  rig.submit(entry);
  rig.submit(sibling);
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(rig.order(1).remaining, 2U);
  EXPECT_EQ(rig.order(2).remaining, 2U);
  EXPECT_EQ(rig.order(2).oco_reduced, 1U);
  EXPECT_EQ(rig.stats().oco_reductions, k1);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Linkage, ASiblingCancelledByAFillGivesUpItsPlaceInTheQueue) {
  StreamBuilder s = one_bid();
  const std::int64_t joins = before_next(s);
  s.trade(Side::kAsk, px(29000), 5).fill(1, Side::kBid, px(29000), 5);
  s.cancel(1, Side::kBid, px(29000), 5).last();
  s.add(4, Side::kBid, px(28999, 3), 5).last();
  s.trade(Side::kAsk, px(28999, 3), 5).fill(4, Side::kBid, px(28999, 3), 5);
  s.cancel(4, Side::kBid, px(28999, 3), 5).last();

  QueueRig<TypeParam> rig{s};
  Order taker = limit_order(1, Side::kBid, ticks(29000, 1), 1, joins);
  taker.oco_group = 7;
  Order sibling = limit_order(2, Side::kBid, ticks(28999, 3) + 1, 1, joins);
  sibling.oco_group = 7;
  rig.submit(taker);
  rig.submit(sibling);
  const std::vector<Fill> fills = rig.run();

  ASSERT_EQ(fills.size(), std::size_t{1});
  EXPECT_EQ(fills[0].order_id, OrderId{1});
  EXPECT_EQ(rig.order(2).status, OrderStatus::kOcoCancelled);
  EXPECT_TRUE(rig.clean());
}

TYPED_TEST(Linkage, ADuplicateIdAndAnUnknownCancelAreRefusedAsTheOtherEngineRefusesThem) {
  StreamBuilder s = one_bid();
  QueueRig<TypeParam> rig{s};
  rig.engine().submit(limit_order(1, Side::kBid, ticks(29000), 1, 0));

  EXPECT_THROW(rig.engine().submit(limit_order(1, Side::kBid, ticks(29000), 1, 0)), ReplayError);
  EXPECT_THROW(rig.engine().submit(limit_order(2, Side::kNone, ticks(29000), 1, 0)), ReplayError);
  EXPECT_THROW(rig.engine().cancel(9), ReplayError);
  EXPECT_THROW((void)rig.engine().order(9), ReplayError);
}

TEST(QueueReplayConfigured, NeedsAnInstrumentAndAProtectionBandThatIsNotNegative) {
  QueueReplayConfig config = queue_config();
  config.instrument_id = 0;
  Book book;
  const std::vector<MboMsg> none;

  EXPECT_THROW((QueueReplay<Book>{book, std::make_unique<MboSpanSource>(none), {}, config}),
               ReplayError);
  EXPECT_THROW((void)ProtectionBand{-1}, ReplayError);
}

TEST(RequireFifo, AnInstrumentMatchedAnyOtherWayIsRefusedByName) {
  InstrumentDefinition fifo;
  fifo.instrument_id = kIid;
  fifo.raw_symbol = "NQU6";
  fifo.match_algorithm = 'F';
  EXPECT_NO_THROW(require_fifo(fifo));

  InstrumentDefinition configurable = fifo;
  configurable.raw_symbol = "ZQU6";
  configurable.match_algorithm = 'K';
  try {
    require_fifo(configurable);
    FAIL() << "a configurable-allocation instrument was accepted";
  } catch (const ReplayError& e) {
    EXPECT_NE(std::string{e.what()}.find("ZQU6"), std::string::npos) << e.what();
    EXPECT_NE(std::string{e.what()}.find("0x4b"), std::string::npos) << e.what();
  }
}

}  // namespace
}  // namespace bookreplay
