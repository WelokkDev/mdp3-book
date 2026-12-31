#include "bookreplay/book.hpp"
#include "bookreplay/dbn.hpp"
#include "bookreplay/fast_book.hpp"
#include "bookreplay/fill_oracle.hpp"
#include "bookreplay/order.hpp"
#include "bookreplay/queue_replay.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <gtest/gtest.h>

#include "book_types.hpp"
#include "fifo_stream.hpp"
#include "queue_rig.hpp"
#include "reports.hpp"
#include "requeueing_book.hpp"
#include "toy_stream.hpp"

namespace bookreplay {
namespace {

using testing::as_events;
using testing::fifo_stream;
using testing::kMs;
using testing::kTick;
using testing::limit_order;
using testing::market_order;
using testing::QueueRig;
using testing::RequeueingBook;
using testing::stop_order;

static_assert(QueueBook<RequeueingBook>);

constexpr std::uint32_t kIid = 42004177;

/// No field at its default.
Fill a_fill() {
  Fill f;
  f.seq = 3;
  f.order_id = 7;
  f.oco_group = 2;
  f.ts_ns = 1'000;
  f.ts_event = 900;
  f.price = 29000 * testing::kOne;
  f.price_ticks = 116000;
  f.qty = 2;
  f.remaining = 1;
  f.print_size = 5;
  f.sequence = 41;
  f.walk_level = 1;
  f.side = Side::kBid;
  f.aggressor = Side::kAsk;
  f.reason = FillReason::kQueueReached;
  return f;
}

TEST(FirstFillDifference, TwoRunsThatAgreeHaveNone) {
  const std::vector<Fill> run{a_fill(), a_fill()};

  EXPECT_FALSE(first_fill_difference(run, run));
  EXPECT_FALSE(first_fill_difference({}, {}));
}

TEST(FirstFillDifference, EveryFieldIsCompared) {
  struct Change {
    const char* field;
    void (*apply)(Fill&);
  };

  const std::vector<Change> changes{
      {"seq", [](Fill& f) { ++f.seq; }},
      {"order_id", [](Fill& f) { ++f.order_id; }},
      {"oco_group", [](Fill& f) { ++f.oco_group; }},
      {"ts_ns", [](Fill& f) { ++f.ts_ns; }},
      {"ts_event", [](Fill& f) { ++f.ts_event; }},
      {"price", [](Fill& f) { ++f.price; }},
      {"price_ticks", [](Fill& f) { ++f.price_ticks; }},
      {"qty", [](Fill& f) { ++f.qty; }},
      {"remaining", [](Fill& f) { ++f.remaining; }},
      {"print_size", [](Fill& f) { ++f.print_size; }},
      {"sequence", [](Fill& f) { ++f.sequence; }},
      {"walk_level", [](Fill& f) { ++f.walk_level; }},
      {"side", [](Fill& f) { f.side = Side::kAsk; }},
      {"aggressor", [](Fill& f) { f.aggressor = Side::kNone; }},
      {"reason", [](Fill& f) { f.reason = FillReason::kCrossed; }},
  };

  for (const Change& change : changes) {
    const std::vector<Fill> reference{a_fill(), a_fill()};
    std::vector<Fill> candidate = reference;
    change.apply(candidate[1]);

    const std::optional<FillDifference> d = first_fill_difference(reference, candidate);
    ASSERT_TRUE(d) << change.field;
    EXPECT_EQ(d->index, 1U) << change.field;
    EXPECT_STREQ(d->field, change.field);
    EXPECT_NE(d->reference, d->candidate) << change.field;
  }
}

TEST(FirstFillDifference, TheEarliestFillAndItsFirstFieldAreTheOnesNamed) {
  const std::vector<Fill> reference{a_fill(), a_fill(), a_fill()};
  std::vector<Fill> candidate = reference;
  candidate[1].qty = 9;
  candidate[1].remaining = 0;
  candidate[2].price += kTick;

  const std::optional<FillDifference> d = first_fill_difference(reference, candidate);
  ASSERT_TRUE(d);
  EXPECT_EQ(d->index, 1U);
  EXPECT_STREQ(d->field, "qty");
  EXPECT_EQ(d->reference, 2);
  EXPECT_EQ(d->candidate, 9);
}

TEST(FirstFillDifference, ARunWithMoreFillsDiffersInItsCountWhereTheOtherEnds) {
  const std::vector<Fill> shorter{a_fill()};
  const std::vector<Fill> longer{a_fill(), a_fill(), a_fill()};

  const std::optional<FillDifference> d = first_fill_difference(shorter, longer);
  ASSERT_TRUE(d);
  EXPECT_EQ(d->index, 1U);
  EXPECT_STREQ(d->field, "count");
  EXPECT_EQ(d->reference, 1);
  EXPECT_EQ(d->candidate, 3);
}

TEST(CompareLines, TwoReportsThatAgreeHaveNoDifference) {
  EXPECT_EQ(tools::compare_lines("a\t1\nb\t2\n", "a\t1\nb\t2\n").count, 0U);
  EXPECT_EQ(tools::compare_lines("", "").count, 0U);
}

TEST(CompareLines, TheFirstDifferenceIsNamedWhenOneReportIsAlsoLonger) {
  const tools::LineDifferences d =
      tools::compare_lines("a\t1\nb\t2\nc\t3\n", "a\t1\nb\t9\nc\t8\nd\t4\ne\t5\n");

  EXPECT_EQ(d.count, 4U);
  EXPECT_EQ(d.first_reference, "b\t2");
  EXPECT_EQ(d.first_candidate, "b\t9");
}

TEST(CompareLines, ALineOnlyOneReportHasIsNamedAgainstNothing) {
  const tools::LineDifferences more = tools::compare_lines("a\t1\n", "a\t1\nb\t2\n");
  EXPECT_EQ(more.count, 1U);
  EXPECT_EQ(more.first_reference, "");
  EXPECT_EQ(more.first_candidate, "b\t2");

  const tools::LineDifferences fewer = tools::compare_lines("a\t1\nb\t2\n", "a\t1\n");
  EXPECT_EQ(fewer.count, 1U);
  EXPECT_EQ(fewer.first_reference, "b\t2");
  EXPECT_EQ(fewer.first_candidate, "");
}

/// Each order arrives after the event it was priced on.
std::vector<Order> program(const std::vector<MboMsg>& records) {
  Book book;
  std::vector<Order> orders;
  OrderId id = 1;
  std::size_t events = 0;
  for (const MboMsg& rec : records) {
    book.apply(rec);
    if (!is_event_boundary(rec) || ++events % 20 != 0) {
      continue;
    }
    const std::int64_t bid = book.best_bid(kIid);
    const std::int64_t ask = book.best_ask(kIid);
    if (is_undef_price(bid) || is_undef_price(ask)) {
      continue;
    }
    const auto at = static_cast<std::int64_t>(rec.hd.ts_event);
    const std::int64_t b = bid / kTick;
    const std::int64_t a = ask / kTick;
    orders.push_back(limit_order(id++, Side::kBid, b, 2, at));
    orders.push_back(limit_order(id++, Side::kAsk, a, 2, at));
    if (a - b > 1) {
      orders.push_back(limit_order(id++, Side::kBid, b + 1, 1, at));
    }
    orders.push_back(limit_order(id++, Side::kAsk, b, 3, at));
    orders.push_back(market_order(id++, Side::kBid, 4, at));
    orders.push_back(stop_order(id++, Side::kAsk, b - 2, 1, at));
  }
  return orders;
}

template <typename B>
std::vector<Fill> fills_over(const std::vector<MboMsg>& records, const std::vector<Order>& orders,
                             std::int64_t step_ns = 0) {
  QueueRig<B> rig{records};
  for (const Order& order : orders) {
    rig.submit(order);
    if (order.id % 3 == 0) {
      rig.cancel_at(order.id, order.live_from_ns + 200 * kMs);
    }
  }
  std::vector<Fill> fills;
  const auto keep = [&fills](const std::vector<Fill>& more) {
    fills.insert(fills.end(), more.begin(), more.end());
  };
  if (step_ns != 0) {
    const auto end = static_cast<std::int64_t>(records.back().ts_recv);
    for (auto to = static_cast<std::int64_t>(records.front().ts_recv); to < end; to += step_ns) {
      keep(rig.run(to));
    }
  }
  keep(rig.run());
  EXPECT_TRUE(rig.clean());
  return fills;
}

TEST(FillOracle, TheTwoBooksFillASeededProgramAlike) {
  const std::vector<MboMsg> records = as_events(fifo_stream(6'000, 3));
  const std::vector<Order> orders = program(records);

  const std::vector<Fill> reference = fills_over<Book>(records, orders);
  const std::vector<Fill> fast = fills_over<FastBook>(records, orders);

  EXPECT_GT(reference.size(), orders.size() / 2);
  EXPECT_FALSE(first_fill_difference(reference, fast));
}

TEST(FillOracle, ABookThatRequeuesEveryModifyFillsTheProgramDifferently) {
  const std::vector<MboMsg> records = as_events(fifo_stream(6'000, 3));
  const std::vector<Order> orders = program(records);

  const std::vector<Fill> reference = fills_over<Book>(records, orders);
  const std::vector<Fill> planted = fills_over<RequeueingBook>(records, orders);

  const std::optional<FillDifference> d = first_fill_difference(reference, planted);
  ASSERT_TRUE(d);
  EXPECT_LT(d->index, reference.size());
}

BOOKREPLAY_BOOK_SUITE(FillOracleCursor);

TYPED_TEST(FillOracleCursor, HowTheCursorIsWalkedChangesNoFill) {
  const std::vector<MboMsg> records = as_events(fifo_stream(3'000, 5));
  const std::vector<Order> orders = program(records);

  const std::vector<Fill> at_once = fills_over<TypeParam>(records, orders);
  const std::vector<Fill> stepped = fills_over<TypeParam>(records, orders, 7 * kMs);

  EXPECT_FALSE(at_once.empty());
  EXPECT_FALSE(first_fill_difference(at_once, stepped));
}

}  // namespace
}  // namespace bookreplay
