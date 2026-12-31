#include "bookreplay/dbn.hpp"
#include "bookreplay/order.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "book_types.hpp"
#include "ghosts.hpp"
#include "toy_stream.hpp"

namespace bookreplay {
namespace {

using testing::kBaseTs;
using testing::kTick;
using testing::make_book;
using testing::px;
using testing::status;
using testing::StreamBuilder;
using tools::Ghost;
using tools::Placement;

constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kStart = static_cast<std::int64_t>(kBaseTs);

/// The book stays as `s` left it for the rest of the day.
tools::Day day_of(const StreamBuilder& s, std::int64_t seconds) {
  tools::Day day{};
  day.metadata.start = kBaseTs;
  day.metadata.end = kBaseTs + static_cast<std::uint64_t>(seconds * kSecond);
  day.records = testing::as_events(s.records());
  return day;
}

tools::GhostOptions short_program() {
  tools::GhostOptions opts;
  opts.instrument_id = StreamBuilder{}.instrument_id();
  opts.limit_slot_ns = kSecond;
  opts.market_slot_ns = 2 * kSecond;
  opts.horizon_ns = 2 * kSecond;
  return opts;
}

StatusMsg trading_from_before_the_day() {
  return status(StreamBuilder{}.instrument_id(), kStatusActionTrading, kTriStateYes, kTriStateYes,
                kBaseTs - static_cast<std::uint64_t>(kSecond));
}

std::size_t count(const std::vector<Ghost>& ghosts, Placement placement) {
  return static_cast<std::size_t>(
      std::count_if(ghosts.begin(), ghosts.end(),
                    [placement](const Ghost& g) { return g.placement == placement; }));
}

BOOKREPLAY_BOOK_SUITE(Ghosts);

TYPED_TEST(Ghosts, EachIsPricedOffTheTouchItsInstantSaw) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5).add(50, Side::kAsk, px(29001), 9).last();
  const tools::Day day = day_of(s, 12);
  const TickScale scale{kTick};
  const std::int64_t bid = scale.to_ticks(px(29000));
  const std::int64_t ask = scale.to_ticks(px(29001));
  tools::GhostOptions opts = short_program();
  opts.stop_ticks = 8;

  TypeParam book = make_book<TypeParam>();
  const tools::DayScan scan = tools::scan_day(
      book, day, std::vector<StatusMsg>{trading_from_before_the_day()}, scale, opts);

  for (const Ghost& g : scan.ghosts) {
    const bool buy = g.order.side == Side::kBid;
    EXPECT_EQ(g.bid, px(29000));
    EXPECT_EQ(g.ask, px(29001));
    EXPECT_EQ(g.cancel_request_ns, g.order.live_from_ns + opts.horizon_ns);
    switch (g.placement) {
      case Placement::kJoin:
        EXPECT_EQ(g.order.limit_ticks, buy ? bid : ask);
        break;
      case Placement::kInside:
        EXPECT_EQ(g.order.limit_ticks, buy ? bid + 1 : ask - 1);
        break;
      case Placement::kBehind:
        EXPECT_EQ(g.order.limit_ticks, buy ? bid - 1 : ask + 1);
        break;
      case Placement::kMarket:
        EXPECT_EQ(g.order.type, OrderType::kMarket);
        break;
      case Placement::kStop:
        EXPECT_EQ(g.order.trigger_ticks, buy ? ask + 8 : bid - 8);
        break;
    }
  }
  const std::size_t joins = count(scan.ghosts, Placement::kJoin);
  const std::size_t stops = count(scan.ghosts, Placement::kStop);
  EXPECT_GE(joins, std::size_t{16});
  EXPECT_EQ(count(scan.ghosts, Placement::kInside), joins);
  EXPECT_EQ(count(scan.ghosts, Placement::kBehind), joins);
  EXPECT_GE(stops, std::size_t{8});
  EXPECT_EQ(count(scan.ghosts, Placement::kMarket), tools::kMarketSizes.size() * stops);
  EXPECT_EQ(scan.inside_without_room, std::uint64_t{0});
}

TYPED_TEST(Ghosts, NothingIsPlacedInsideASpreadOneTickWide) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5).add(50, Side::kAsk, px(29000, 1), 9).last();
  const tools::Day day = day_of(s, 12);

  TypeParam book = make_book<TypeParam>();
  const tools::DayScan scan =
      tools::scan_day(book, day, std::vector<StatusMsg>{trading_from_before_the_day()},
                      TickScale{kTick}, short_program());

  const std::size_t joins = count(scan.ghosts, Placement::kJoin);
  EXPECT_GE(joins, std::size_t{16});
  EXPECT_EQ(count(scan.ghosts, Placement::kInside), std::size_t{0});
  EXPECT_EQ(scan.inside_without_room, joins);
}

TYPED_TEST(Ghosts, AnOrderIsCutShortWhenTradingStopsBeforeItsHorizonAndItsTailAreUp) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5).add(50, Side::kAsk, px(29001), 9).last();
  const tools::Day day = day_of(s, 20);
  const std::int64_t halted = kStart + 10 * kSecond;
  const tools::GhostOptions opts = short_program();
  const std::vector<StatusMsg> statuses{
      trading_from_before_the_day(), status(opts.instrument_id, kStatusActionPreOpen, kTriStateNo,
                                            kTriStateYes, static_cast<std::uint64_t>(halted))};

  TypeParam book = make_book<TypeParam>();
  const tools::DayScan scan = tools::scan_day(book, day, statuses, TickScale{kTick}, opts);

  std::size_t cut = 0;
  for (const Ghost& g : scan.ghosts) {
    const std::int64_t decided = g.order.live_from_ns;
    EXPECT_LT(decided, halted);
    EXPECT_EQ(g.cut_short, decided + opts.horizon_ns + opts.tail_ns >= halted);
    if (g.cut_short) {
      ++cut;
    }
  }
  EXPECT_GT(cut, std::size_t{0});
  EXPECT_LT(cut, scan.ghosts.size());
  EXPECT_GT(scan.instants_outside_trading, std::uint64_t{0});

  // The same first order, with trading now stopping exactly as its tail ends.
  ASSERT_FALSE(scan.ghosts.empty());
  const std::int64_t tail_ends =
      scan.ghosts.front().order.live_from_ns + opts.horizon_ns + opts.tail_ns;
  const std::vector<StatusMsg> stopping_then{
      trading_from_before_the_day(), status(opts.instrument_id, kStatusActionPreOpen, kTriStateNo,
                                            kTriStateYes, static_cast<std::uint64_t>(tail_ends))};
  TypeParam again = make_book<TypeParam>();
  const tools::DayScan rescan = tools::scan_day(again, day, stopping_then, TickScale{kTick}, opts);
  ASSERT_FALSE(rescan.ghosts.empty());
  EXPECT_EQ(rescan.ghosts.front().order.live_from_ns, scan.ghosts.front().order.live_from_ns);
  EXPECT_TRUE(rescan.ghosts.front().cut_short);
}

// The data breaks off inside an event, and a snapshot four seconds later
// restates the book a hundred points away.
TYPED_TEST(Ghosts, NothingIsPricedOffTheTouchFromBeforeAGap) {
  StreamBuilder s;
  s.add(1, Side::kBid, px(29000), 5).add(50, Side::kAsk, px(29001), 9).last();
  s.trade(Side::kAsk, px(29000), 2).fill(1, Side::kBid, px(29000), 2);
  const std::size_t restated = s.records().size();
  s.clear();
  s.add(4, Side::kBid, px(29100), 4).snapshot();
  s.add(61, Side::kAsk, px(29101), 2).snapshot().last();
  const std::size_t resumed = s.records().size();
  s.add(5, Side::kBid, px(29100, 1), 1).last();

  tools::Day day = day_of(s, 16);
  for (std::size_t i = restated; i < day.records.size(); ++i) {
    day.records[i].ts_recv += static_cast<std::uint64_t>(4 * kSecond);
  }
  MboMsg& next = day.records.at(resumed);
  next.ts_recv += static_cast<std::uint64_t>(4 * kSecond);
  next.hd.ts_event += static_cast<std::uint64_t>(8 * kSecond);
  const auto gap_closed = static_cast<std::int64_t>(day.records.at(restated).ts_recv);
  const auto trading_again = static_cast<std::int64_t>(next.ts_recv);

  TypeParam book = make_book<TypeParam>();
  const tools::DayScan scan =
      tools::scan_day(book, day, std::vector<StatusMsg>{trading_from_before_the_day()},
                      TickScale{kTick}, short_program());

  std::size_t before = 0;
  std::size_t after = 0;
  for (const Ghost& g : scan.ghosts) {
    const std::int64_t decided = g.order.live_from_ns;
    if (decided < gap_closed) {
      EXPECT_EQ(g.bid, px(29000));
      ++before;
    } else {
      EXPECT_GE(decided, trading_again);
      EXPECT_EQ(g.bid, px(29100, 1));
      ++after;
    }
  }
  EXPECT_GT(before, std::size_t{0});
  EXPECT_GT(after, std::size_t{0});
  EXPECT_GT(scan.instants_without_two_sides, std::uint64_t{0});

  ASSERT_EQ(scan.touches.size(), std::size_t{3});
  EXPECT_EQ(scan.touches[1].bid, kUndefPrice);
  EXPECT_EQ(scan.touches[2].bid, px(29100, 1));
  EXPECT_EQ(scan.touches[2].ts_event, static_cast<std::int64_t>(next.hd.ts_event));
}

}  // namespace
}  // namespace bookreplay
