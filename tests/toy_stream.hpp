// Hand-built MBO streams, the status records that gate them, and the
// definition records that say what each instrument is.
//
// Shapes here are copied from what a real GLBX.MDP3 file actually contains,
// not from what the format permits. The snapshot preamble in particular
// mirrors record #1 of glbx-mdp3-20260805.mbo.dbn.zst verbatim: action='R',
// order_id=0, size=0, price=UNDEF_PRICE, side='N', flags=F_SNAPSHOT|
// F_BAD_TS_RECV, with ts_event trailing ts_recv by days.

#ifndef BOOKREPLAY_TESTS_TOY_STREAM_HPP
#define BOOKREPLAY_TESTS_TOY_STREAM_HPP

#include "bookreplay/dbn.hpp"

#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "dbn_encoder.hpp"

namespace bookreplay::testing {

inline constexpr std::int64_t kOne = kPriceScale;

/// MNQ/NQ tick: 0.25.
inline constexpr std::int64_t kTick = kPriceScale / 4;

/// NQ calendar spread tick: 0.05.
inline constexpr std::int64_t kSpreadTick = kPriceScale / 20;

[[nodiscard]] constexpr std::int64_t px(std::int64_t whole, std::int64_t ticks = 0) {
  return whole * kOne + ticks * kTick;
}

inline constexpr std::uint64_t kBaseTs = 1'785'888'000'000'000'000ULL;  // 2026-08-05T00:00:00Z

inline constexpr std::uint64_t kSeptemberExpiry = 1'789'738'200'000'000'000ULL;  // NQU6
inline constexpr std::uint64_t kDecemberExpiry = 1'797'604'200'000'000'000ULL;   // NQZ6

/// An outright as the NQ.FUT definition pull delivers one: sent before the
/// file's window opens, and received in the batch at its start.
[[nodiscard]] inline InstrumentDefMsg outright(std::uint32_t instrument_id,
                                               std::string_view raw_symbol,
                                               std::int64_t tick = kTick,
                                               std::uint64_t expiration = kSeptemberExpiry) {
  InstrumentDefMsg r{};
  r.hd.length = kLengthUnits<InstrumentDefMsg>;
  r.hd.rtype = kRTypeInstrumentDef;
  r.hd.publisher_id = 1;
  r.hd.instrument_id = instrument_id;
  r.hd.ts_event = kBaseTs - 43'200'000'000'000;
  r.ts_recv = kBaseTs;
  r.min_price_increment = tick;
  r.display_factor = 10'000'000;
  r.expiration = expiration;
  r.activation = 1'742'563'800'000'000'000ULL;  // 2025-03-21T13:30:00Z
  r.raw_instrument_id = instrument_id;
  r.market_depth = 10;
  r.tick_rule = 255;
  set_cstr(r.currency, "USD");
  set_cstr(r.raw_symbol, raw_symbol);
  set_cstr(r.exchange, "XCME");
  set_cstr(r.asset, "NQ");
  set_cstr(r.cfi, "FFIXSX");
  r.instrument_class = static_cast<char>(InstrumentClass::kFuture);
  r.match_algorithm = 'F';
  r.security_update_action = kSecurityUpdateAdd;
  r.leg_side = static_cast<char>(Side::kNone);
  return r;
}

/// The pull delivers each NQ calendar spread as one of these per leg, every one
/// under the spread's own id and carrying the spread's increment, not the leg's.
[[nodiscard]] inline InstrumentDefMsg spread_leg(std::uint32_t instrument_id,
                                                 std::string_view raw_symbol,
                                                 std::uint16_t leg_index,
                                                 std::uint32_t leg_instrument_id,
                                                 std::string_view leg_raw_symbol, Side leg_side,
                                                 std::int64_t tick = kSpreadTick) {
  InstrumentDefMsg r = outright(instrument_id, raw_symbol, tick);
  r.instrument_class = static_cast<char>(InstrumentClass::kFutureSpread);
  set_cstr(r.cfi, "FMIXSX");
  set_cstr(r.secsubtype, "EQ");
  r.leg_count = 2;
  r.leg_index = leg_index;
  r.leg_instrument_id = leg_instrument_id;
  r.leg_ratio_qty_numerator = 1;
  r.leg_ratio_qty_denominator = 1;
  set_cstr(r.leg_raw_symbol, leg_raw_symbol);
  r.leg_instrument_class = static_cast<char>(InstrumentClass::kFuture);
  r.leg_side = static_cast<char>(leg_side);
  return r;
}

/// One status record. `is_trading` is a parameter of its own rather than
/// something derived from the action, because the venue sets the two
/// independently: a halt arrives as a pre-open that is not trading.
[[nodiscard]] inline StatusMsg status(std::uint32_t instrument_id, std::uint16_t action,
                                      char is_trading, char is_quoting = kTriStateYes,
                                      std::uint64_t ts_event = kBaseTs) {
  StatusMsg r{};
  r.hd.length = kLengthUnits<StatusMsg>;
  r.hd.rtype = kRTypeStatus;
  r.hd.publisher_id = 1;
  r.hd.instrument_id = instrument_id;
  r.hd.ts_event = ts_event;
  r.ts_recv = ts_event;
  r.action = action;
  r.reason = 1;
  r.trading_event = 0;
  r.is_trading = is_trading;
  r.is_quoting = is_quoting;
  r.is_short_sell_restricted = kTriStateNotAvailable;
  return r;
}

class StreamBuilder {
 public:
  explicit StreamBuilder(std::uint32_t instrument_id = 42004177) : instrument_id_(instrument_id) {}

  StreamBuilder& clear() {
    MboMsg& r = push('R', Side::kNone, 0, kUndefPrice, 0);
    r.flags = kFlagSnapshot | kFlagBadTsRecv;
    r.hd.ts_event = base_ts_ - 216'000'000'000'000;
    return *this;
  }

  /// The venue's own clear, mid-session, where `clear` opens a snapshot.
  StreamBuilder& clear_now() {
    push('R', Side::kNone, 0, kUndefPrice, 0);
    return *this;
  }

  StreamBuilder& add(std::uint64_t order_id, Side side, std::int64_t price, std::uint32_t size) {
    push('A', side, order_id, price, size);
    return *this;
  }

  StreamBuilder& cancel(std::uint64_t order_id, Side side, std::int64_t price, std::uint32_t size) {
    push('C', side, order_id, price, size);
    return *this;
  }

  StreamBuilder& modify(std::uint64_t order_id, Side side, std::int64_t price, std::uint32_t size) {
    push('M', side, order_id, price, size);
    return *this;
  }

  /// Aggressor print. `side` is the AGGRESSOR side in Databento MBO: Bid for
  /// a buy lifting the offer. It carries no resting order_id.
  StreamBuilder& trade(Side side, std::int64_t price, std::uint32_t size) {
    push('T', side, 0, price, size);
    return *this;
  }

  /// Names the order that aggressed, on the print just pushed. The venue
  /// does; most tests here have no use for it.
  StreamBuilder& aggressor(std::uint64_t order_id) {
    records_.back().order_id = order_id;
    return *this;
  }

  /// Per-resting-order fill attribution. READ-ONLY: the matching size
  /// reduction arrives separately as C or M.
  StreamBuilder& fill(std::uint64_t order_id, Side side, std::int64_t price, std::uint32_t size) {
    push('F', side, order_id, price, size);
    return *this;
  }

  /// The post-renormalization standalone event-boundary carrier.
  StreamBuilder& none() {
    MboMsg& r = push('N', Side::kNone, 0, kUndefPrice, 0);
    r.flags = kFlagLast;
    return *this;
  }

  StreamBuilder& last() {
    records_.back().flags |= kFlagLast;
    return *this;
  }

  StreamBuilder& snapshot() {
    records_.back().flags |= kFlagSnapshot | kFlagBadTsRecv;
    return *this;
  }

  StreamBuilder& set_flags(std::uint8_t flags) {
    records_.back().flags |= flags;
    return *this;
  }

  /// Deliberately corrupt the most recent record, for the well-formedness check.
  StreamBuilder& corrupt_action(char c) {
    records_.back().action = c;
    return *this;
  }

  /// Switch the stream to another instrument, keeping one sequence across
  /// both, as a real file has.
  StreamBuilder& instrument(std::uint32_t instrument_id) {
    instrument_id_ = instrument_id;
    return *this;
  }

  [[nodiscard]] const std::vector<MboMsg>& records() const noexcept { return records_; }

  [[nodiscard]] std::uint32_t instrument_id() const noexcept { return instrument_id_; }

  [[nodiscard]] std::uint64_t next_ts_event() const noexcept {
    return base_ts_ + seq_ * std::uint64_t{1'000'000};
  }

 private:
  MboMsg& push(char action, Side side, std::uint64_t order_id, std::int64_t price,
               std::uint32_t size) {
    MboMsg r{};
    r.hd.length = kMboLengthUnits;
    r.hd.rtype = kRTypeMbo;
    r.hd.publisher_id = 1;
    r.hd.instrument_id = instrument_id_;
    r.hd.ts_event = next_ts_event();
    r.order_id = order_id;
    r.price = price;
    r.size = size;
    r.flags = 0;
    r.channel_id = 0;
    r.action = action;
    r.side = static_cast<char>(side);
    r.ts_recv = r.hd.ts_event + 500;
    r.ts_in_delta = 250;
    r.sequence = seq_;
    ++seq_;
    records_.push_back(r);
    return records_.back();
  }

  std::uint32_t instrument_id_;
  std::uint64_t base_ts_ = kBaseTs;
  std::uint32_t seq_ = 1;
  std::vector<MboMsg> records_;
};

/// Gives an event's records one `ts_event`, as the venue does. A snapshot that
/// begins inside an event ends it.
[[nodiscard]] inline std::vector<MboMsg> as_events(std::vector<MboMsg> records) {
  std::unordered_map<std::uint32_t, std::uint64_t> open;
  for (MboMsg& rec : records) {
    if (has_flag(rec, kFlagSnapshot)) {
      open.erase(rec.hd.instrument_id);
      continue;
    }
    const auto it = open.try_emplace(rec.hd.instrument_id, rec.hd.ts_event).first;
    rec.hd.ts_event = it->second;
    if (is_event_boundary(rec)) {
      open.erase(it);
    }
  }
  return records;
}

/// A two-sided book with a one-tick spread.
inline StreamBuilder opening_snapshot() {
  StreamBuilder b;
  b.clear();
  b.add(100, Side::kBid, px(29000, 0), 10).snapshot();
  b.add(101, Side::kBid, px(28999, 3), 7).snapshot();
  b.add(200, Side::kAsk, px(29000, 1), 10).snapshot();
  b.add(201, Side::kAsk, px(29000, 2), 7).snapshot().last();
  return b;
}

inline std::vector<MboMsg> iceberg_then_market_moves_up() {
  StreamBuilder b = opening_snapshot();

  b.trade(Side::kBid, px(29000, 1), 5);
  b.fill(999'999, Side::kAsk, px(29000, 1), 5);  // order_id never Added
  b.none();

  b.cancel(200, Side::kAsk, px(29000, 1), 10);
  b.cancel(201, Side::kAsk, px(29000, 2), 7).last();

  b.add(300, Side::kBid, px(29005, 0), 12);
  b.add(400, Side::kAsk, px(29005, 1), 12).last();

  return b.records();
}

/// A clean event: aggressor print, per-order attribution, and the size
/// reduction arriving as its own Cancel. That is where every reduction
/// actually comes from.
inline std::vector<MboMsg> clean_trade_event() {
  StreamBuilder b = opening_snapshot();
  b.trade(Side::kBid, px(29000, 1), 10);
  b.fill(200, Side::kAsk, px(29000, 1), 10);
  b.cancel(200, Side::kAsk, px(29000, 1), 10).last();
  return b.records();
}

}  // namespace bookreplay::testing

#endif  // BOOKREPLAY_TESTS_TOY_STREAM_HPP
