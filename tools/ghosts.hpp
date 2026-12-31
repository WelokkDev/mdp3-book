// The seeded program of hypothetical orders that the fill tools run. A ghost is
// priced off the touch the capture clock showed at a random instant, and left
// alone until a fixed horizon cancels it. The instants come from the seed and the
// file's window alone, so every engine and latency gets the same orders.

#ifndef BOOKREPLAY_TOOLS_GHOSTS_HPP
#define BOOKREPLAY_TOOLS_GHOSTS_HPP

#include "bookreplay/book_view.hpp"
#include "bookreplay/dbn.hpp"
#include "bookreplay/dbn_reader.hpp"
#include "bookreplay/mbo_source.hpp"
#include "bookreplay/order.hpp"
#include "bookreplay/session_gate.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "cli.hpp"

namespace bookreplay::tools {

struct Day {
  DbnMetadata metadata;
  std::vector<MboMsg> records;
};

inline Day read_day(const std::string& path) {
  DbnMboSource source{std::filesystem::path{path}};
  Day day{source.metadata(), {}};
  while (const MboMsg* rec = source.next()) {
    day.records.push_back(*rec);
  }
  return day;
}

enum class Placement : std::uint8_t {
  kJoin,
  kInside,  ///< one tick better than the touch, where the spread leaves room
  kBehind,  ///< one tick worse
  kMarket,
  kStop,
};

inline constexpr std::array<std::uint32_t, 4> kMarketSizes{1, 5, 20, 50};

struct GhostOptions {
  std::uint32_t instrument_id = 0;
  std::uint64_t seed = 1;
  /// One instant in each slot, uniform within it.
  std::int64_t limit_slot_ns = 10'000'000'000;
  std::int64_t market_slot_ns = 60'000'000'000;
  /// To the cancel's request. A ghost can still fill until it takes effect.
  std::int64_t horizon_ns = 300'000'000'000;
  /// Room after the last horizon for its cancel to land before the file ends.
  std::int64_t tail_ns = 1'000'000'000;
  /// Above zero, each market instant also sends a stop this far past the touch.
  std::int64_t stop_ticks = 0;
};

/// A ghost's id is one more than its place in the program.
struct Ghost {
  Order order{};
  Placement placement = Placement::kJoin;
  std::int64_t cancel_request_ns = kNever;
  /// The touch the order was priced off.
  std::int64_t bid = kUndefPrice;
  std::int64_t ask = kUndefPrice;
  /// The status records stop trading before the horizon and tail are up.
  bool cut_short = false;
};

/// False, without a message, where `flag` is not a period.
[[nodiscard]] inline bool read_period(const char* tool, const std::string& flag, const char* text,
                                      GhostOptions& opts) {
  std::int64_t* period = nullptr;
  if (flag == "--horizon-s") {
    period = &opts.horizon_ns;
  } else if (flag == "--limit-every-s") {
    period = &opts.limit_slot_ns;
  } else if (flag == "--market-every-s") {
    period = &opts.market_slot_ns;
  } else {
    return false;
  }
  constexpr std::int64_t kSecond = 1'000'000'000;
  std::int64_t seconds = 0;
  if (!parse_i64(text, seconds) || seconds < 1 ||
      seconds > std::numeric_limits<std::int64_t>::max() / kSecond) {
    std::fprintf(stderr, "%s: %s takes a whole number of seconds, at least 1\n", tool,
                 flag.c_str());
    return false;
  }
  *period = seconds * kSecond;
  return true;
}

inline constexpr const char* kPeriodUsage =
    "[--horizon-s N] [--limit-every-s N] [--market-every-s N]";

/// Prices are undefined where there was no two-sided market in trading.
struct TouchPoint {
  std::int64_t ts_event = 0;
  std::int64_t bid = kUndefPrice;
  std::int64_t ask = kUndefPrice;
};

inline constexpr std::int64_t kBucketNs = 1'800'000'000'000;
inline constexpr std::size_t kBuckets = 48;

/// Instants and samples are on the capture clock, the rest on the venue's.
struct Bucket {
  std::uint64_t prints = 0;
  std::uint64_t volume = 0;
  std::uint64_t touch_changes = 0;
  std::int64_t high = std::numeric_limits<std::int64_t>::min();
  std::int64_t low = std::numeric_limits<std::int64_t>::max();
  std::uint64_t instants = 0;
  /// Limit-order instants between two events on a two-sided book.
  std::uint64_t samples = 0;
  std::uint64_t one_tick_spreads = 0;
  std::uint64_t spread_ticks = 0;
  std::uint64_t touch_lots = 0;
  std::uint64_t touch_orders = 0;
};

struct DayScan {
  std::vector<Ghost> ghosts;
  std::vector<TouchPoint> touches;
  std::int64_t last_ts_event = kNotStarted;
  std::uint64_t records = 0;
  std::uint64_t instants = 0;
  std::uint64_t instants_outside_trading = 0;
  std::uint64_t instants_without_two_sides = 0;
  std::uint64_t inside_without_room = 0;
  std::array<Bucket, kBuckets> buckets{};
};

namespace detail {

/// splitmix64's finalizer.
[[nodiscard]] constexpr std::uint64_t mixed(std::uint64_t x) noexcept {
  x += 0x9E3779B97F4A7C15ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  return x ^ (x >> 31);
}

class Slots {
 public:
  Slots(std::uint64_t seed, std::uint64_t stream, std::int64_t start, std::int64_t slot_ns)
      : seed_(mixed(seed ^ mixed(stream))), start_(start), slot_ns_(slot_ns) {}

  [[nodiscard]] std::int64_t instant() const noexcept {
    const std::uint64_t within = mixed(seed_ ^ slot_) % static_cast<std::uint64_t>(slot_ns_);
    return start_ + static_cast<std::int64_t>(slot_) * slot_ns_ + static_cast<std::int64_t>(within);
  }

  void next() noexcept { ++slot_; }

 private:
  std::uint64_t seed_;
  std::int64_t start_;
  std::int64_t slot_ns_;
  std::uint64_t slot_ = 0;
};

[[nodiscard]] inline std::size_t bucket_of(std::int64_t ts_ns) noexcept {
  constexpr std::int64_t kDayNs = kBucketNs * static_cast<std::int64_t>(kBuckets);
  return static_cast<std::size_t>((ts_ns % kDayNs) / kBucketNs);
}

}  // namespace detail

template <typename B>
DayScan scan_day(B& book, const Day& day, std::span<const StatusMsg> statuses,
                 const TickScale& scale, const GhostOptions& opts) {
  const std::uint32_t iid = opts.instrument_id;
  const std::int64_t tick = scale.tick_size();
  const auto start = static_cast<std::int64_t>(day.metadata.start);
  const std::int64_t last_record =
      day.records.empty() ? start : static_cast<std::int64_t>(day.records.back().ts_recv);
  const std::int64_t end =
      day.metadata.end ? static_cast<std::int64_t>(*day.metadata.end) : last_record;
  const std::int64_t last_instant = end - opts.horizon_ns - opts.tail_ns;

  DayScan out;
  detail::Slots limits{opts.seed, 1, start, opts.limit_slot_ns};
  detail::Slots markets{opts.seed, 2, start, opts.market_slot_ns};
  // One gate per clock: instants are on the capture's, events on the venue's.
  SessionGate decided{statuses, iid, false};
  SessionGate matched{statuses, iid, false};

  std::int64_t seen_bid = kUndefPrice;
  std::int64_t seen_ask = kUndefPrice;
  std::int64_t last_bid = kUndefPrice;
  std::int64_t last_ask = kUndefPrice;
  bool event_open = false;
  bool continuous = false;
  std::int64_t venue_now = kNotStarted;
  std::int64_t next_at = kNotStarted;

  std::vector<std::int64_t> halts;
  {
    SessionGate ahead{statuses, iid, false};
    while (const std::optional<SessionGate::Change> change = ahead.take_change_before(kNever)) {
      if (!change->trading) {
        halts.push_back(change->ts_event);
      }
    }
  }

  const auto place = [&](std::int64_t at, Placement placement, const Order& order) {
    const auto halt = std::upper_bound(halts.begin(), halts.end(), at);
    Ghost g;
    g.order = order;
    g.order.id = out.ghosts.size() + 1;
    g.order.live_from_ns = at;
    g.placement = placement;
    g.cancel_request_ns = at + opts.horizon_ns;
    g.bid = seen_bid;
    g.ask = seen_ask;
    g.cut_short = halt != halts.end() && *halt <= at + opts.horizon_ns + opts.tail_ns;
    out.ghosts.push_back(g);
  };

  const auto decide = [&](std::int64_t at, bool market) {
    ++out.instants;
    // One past it, so an order decided at the instant of a halt meets the halt.
    while (decided.take_change_before(at + 1)) {
    }
    if (!decided.continuous_at(at)) {
      ++out.instants_outside_trading;
      return;
    }
    Bucket& bucket = out.buckets[detail::bucket_of(at)];
    if (!market) {
      ++bucket.instants;
    }
    if (is_undef_price(seen_bid) || is_undef_price(seen_ask) || seen_bid >= seen_ask) {
      ++out.instants_without_two_sides;
      return;
    }
    const std::int64_t bid = scale.to_ticks(seen_bid);
    const std::int64_t ask = scale.to_ticks(seen_ask);
    const std::int64_t spread = (seen_ask - seen_bid) / tick;
    // The book inside an event is half written, so its depth is not sampled.
    if (!market && !event_open) {
      const std::optional<LevelView> bids = level_view(book, iid, Side::kBid, seen_bid);
      const std::optional<LevelView> asks = level_view(book, iid, Side::kAsk, seen_ask);
      ++bucket.samples;
      bucket.spread_ticks += static_cast<std::uint64_t>(spread);
      if (spread == 1) {
        ++bucket.one_tick_spreads;
      }
      bucket.touch_lots += (bids ? bids->total : 0) + (asks ? asks->total : 0);
      bucket.touch_orders += (bids ? bids->count : 0) + (asks ? asks->count : 0);
    }
    for (const Side side : {Side::kBid, Side::kAsk}) {
      const bool buy = side == Side::kBid;
      Order order;
      order.side = side;
      if (market) {
        order.type = OrderType::kMarket;
        for (const std::uint32_t qty : kMarketSizes) {
          order.qty = qty;
          place(at, Placement::kMarket, order);
        }
        if (opts.stop_ticks > 0) {
          order.type = OrderType::kStop;
          order.qty = 1;
          order.trigger_ticks = buy ? ask + opts.stop_ticks : bid - opts.stop_ticks;
          place(at, Placement::kStop, order);
        }
        continue;
      }
      const std::int64_t own = buy ? bid : ask;
      const std::int64_t better = buy ? 1 : -1;
      order.type = OrderType::kLimit;
      order.qty = 1;
      order.limit_ticks = own;
      place(at, Placement::kJoin, order);
      if (spread < 2) {
        ++out.inside_without_room;
      } else {
        order.limit_ticks = own + better;
        place(at, Placement::kInside, order);
      }
      order.limit_ticks = own - better;
      place(at, Placement::kBehind, order);
    }
  };

  const auto decide_until = [&](std::int64_t before) {
    while (true) {
      const std::int64_t limit_at = limits.instant();
      const std::int64_t market_at = markets.instant();
      const bool market = market_at < limit_at;
      next_at = market ? market_at : limit_at;
      if (next_at >= before || next_at >= last_instant) {
        return;
      }
      decide(next_at, market);
      (market ? markets : limits).next();
    }
  };

  const auto note_touch = [&](std::int64_t bid, std::int64_t ask) {
    if (bid == last_bid && ask == last_ask) {
      return;
    }
    out.touches.push_back(TouchPoint{venue_now, bid, ask});
    if (!is_undef_price(bid)) {
      ++out.buckets[detail::bucket_of(venue_now)].touch_changes;
    }
    last_bid = bid;
    last_ask = ask;
  };

  for (const MboMsg& rec : day.records) {
    ++out.records;
    // What an instant can know is what was captured up to it.
    if (static_cast<std::int64_t>(rec.ts_recv) > next_at) {
      decide_until(static_cast<std::int64_t>(rec.ts_recv));
    }
    const bool snapshot = has_flag(rec, kFlagSnapshot);
    if (!snapshot) {
      out.last_ts_event = std::max(out.last_ts_event, static_cast<std::int64_t>(rec.hd.ts_event));
    }
    if (snapshot && rec.hd.instrument_id == iid && action_of(rec) == Action::kClear) {
      // The gap took the event's last record and any change of touch.
      event_open = false;
      seen_bid = kUndefPrice;
      seen_ask = kUndefPrice;
      note_touch(kUndefPrice, kUndefPrice);
    }
    const bool ours = rec.hd.instrument_id == iid && !snapshot;
    if (ours && !event_open) {
      event_open = true;
      venue_now = std::max(venue_now, static_cast<std::int64_t>(rec.hd.ts_event));
      while (matched.take_change_before(venue_now)) {
      }
      continuous = matched.continuous_at(venue_now);
    }
    if (ours && continuous && action_of(rec) == Action::kTrade) {
      Bucket& bucket = out.buckets[detail::bucket_of(venue_now)];
      ++bucket.prints;
      bucket.volume += rec.size;
      bucket.high = std::max(bucket.high, rec.price);
      bucket.low = std::min(bucket.low, rec.price);
    }
    book.apply(rec);
    if (ours && is_event_boundary(rec)) {
      event_open = false;
      seen_bid = book.best_bid(iid);
      seen_ask = book.best_ask(iid);
      const bool two_sided = continuous && !is_undef_price(seen_bid) && !is_undef_price(seen_ask) &&
                             seen_bid < seen_ask;
      note_touch(two_sided ? seen_bid : kUndefPrice, two_sided ? seen_ask : kUndefPrice);
    }
  }
  decide_until(end);
  return out;
}

/// A packet's records share both keys, so this is only where to start reading.
[[nodiscard]] inline std::optional<std::size_t> record_of(const Day& day,
                                                          std::uint32_t instrument_id,
                                                          std::int64_t ts_ns,
                                                          std::uint32_t sequence) {
  const auto first = std::lower_bound(day.records.begin(), day.records.end(), ts_ns,
                                      [](const MboMsg& rec, std::int64_t at) {
                                        return static_cast<std::int64_t>(rec.ts_recv) < at;
                                      });
  for (auto it = first; it != day.records.end() && static_cast<std::int64_t>(it->ts_recv) == ts_ns;
       ++it) {
    if (it->hd.instrument_id == instrument_id && it->sequence == sequence) {
      return static_cast<std::size_t>(it - day.records.begin());
    }
  }
  return std::nullopt;
}

template <typename Engine>
std::vector<Fill> run_program(Engine& engine, std::span<const Ghost> ghosts) {
  std::vector<Fill> fills;
  const auto keep = [&fills](std::span<const Fill> more) {
    fills.insert(fills.end(), more.begin(), more.end());
  };
  for (const Ghost& g : ghosts) {
    keep(engine.advance_to(g.order.live_from_ns));
    engine.submit(g.order);
    engine.cancel_at(g.order.id, g.cancel_request_ns);
  }
  keep(engine.advance_to(kNever));
  return fills;
}

}  // namespace bookreplay::tools

#endif  // BOOKREPLAY_TOOLS_GHOSTS_HPP
