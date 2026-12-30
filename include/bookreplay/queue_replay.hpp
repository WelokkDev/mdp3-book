// A fill engine that keeps a book. Each order is held beside the book at the
// place in the queue it would have taken, and fills when the venue's records
// show quantity getting that far. Orders never enter the book or move it, so
// two that take liquidity close together can fill from the same resting lots.

#ifndef BOOKREPLAY_QUEUE_REPLAY_HPP
#define BOOKREPLAY_QUEUE_REPLAY_HPP

#include "bookreplay/book.hpp"
#include "bookreplay/book_view.hpp"
#include "bookreplay/dbn.hpp"
#include "bookreplay/definition.hpp"
#include "bookreplay/mbo_source.hpp"
#include "bookreplay/order.hpp"
#include "bookreplay/order_ledger.hpp"
#include "bookreplay/queue_positions.hpp"
#include "bookreplay/session_gate.hpp"

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace bookreplay {

template <typename B>
concept QueueBook = requires(B& book, const B& held, const MboMsg& rec, std::uint32_t instrument_id,
                             std::uint64_t order_id, Side side, std::int64_t price) {
  { book.apply(rec) };
  { held.last_stamp() } -> std::convertible_to<std::uint64_t>;
  { held.best_bid(instrument_id) } -> std::convertible_to<std::int64_t>;
  { held.best_ask(instrument_id) } -> std::convertible_to<std::int64_t>;
  {
    resting_view(held, instrument_id, order_id)
  } -> std::convertible_to<std::optional<RestingView>>;
  { level_view(held, instrument_id, side, price) } -> std::convertible_to<std::optional<LevelView>>;
  { ladder_view(held, instrument_id, side) } -> std::convertible_to<std::vector<LevelView>>;
  {
    queue_view(held, instrument_id, side, price)
  } -> std::convertible_to<std::vector<std::uint64_t>>;
};

enum class ArrivalClock : std::uint8_t {
  kVenue,  ///< `ts_event`
  /// `ts_recv`, as `Replay` judges. Admits an order into events the venue ran
  /// before it arrived but published after; here so that error can be measured.
  kCapture,
};

/// Ticks past the touch, or past a stop's trigger, that an order with no limit
/// may trade before the rest of it rests. No default: it is the product's.
class ProtectionBand {
 public:
  ProtectionBand() = delete;

  constexpr explicit ProtectionBand(std::int64_t ticks) : ticks_(ticks) {
    if (ticks < 0) {
      throw ReplayError("a protection band cannot be negative");
    }
  }

  [[nodiscard]] constexpr std::int64_t ticks() const noexcept { return ticks_; }

 private:
  std::int64_t ticks_;
};

struct QueueReplayConfig {
  Latency latency;
  TickScale scale;
  ProtectionBand protection;
  std::uint32_t instrument_id = 0;
  ArrivalClock arrival_clock = ArrivalClock::kVenue;
  /// Off, each order is filled as if it were the only one sent.
  bool orders_share_queue = true;
  /// Fills an order from an opposite one that came to rest at or through its
  /// price without trading. An assumption: whether it would have been sent at
  /// that price with ours showing, no record can say.
  bool credit_crossings = false;
  /// The instrument's state before its first status record.
  bool trading_at_start = false;
  std::size_t reserve_live_orders = 64;
  std::size_t reserve_fills_per_advance = 256;
};

struct QueueReplayStats : OrderLedgerStats, QueueCounters {
  std::uint64_t records = 0;
  /// The instrument's, in continuous trading.
  std::uint64_t events = 0;
  std::uint64_t prints = 0;
  std::uint64_t unusable_prints = 0;    ///< no price or no size
  std::uint64_t unfinished_events = 0;  ///< the data broke off inside them
  std::uint64_t arrivals = 0;
  std::uint64_t queue_fills = 0;
  std::uint64_t through_fills = 0;
  std::uint64_t remainder_fills = 0;  ///< from what an aggressor had left
  std::uint64_t cross_fills = 0;      ///< from `credit_crossings`
  std::uint64_t walk_fills = 0;
  std::uint64_t walked_qty = 0;
  /// Trade-throughs that left an older order resting at our price: price
  /// priority broken in the data.
  std::uint64_t through_with_visible_ahead = 0;
  std::uint64_t session_rejects = 0;
  std::uint64_t session_voids = 0;
  std::uint64_t clear_voids = 0;
  std::uint64_t market_rejects = 0;  ///< no opposite side to price from
};

/// Throws ReplayError unless the venue matches the instrument first in, first
/// out. Under any other algorithm an order has no one place in a queue.
void require_fifo(const InstrumentDefinition& instrument);

template <QueueBook B>
class QueueReplay {
 public:
  /// `book` must outlive the engine and be touched by nothing else meanwhile.
  QueueReplay(B& book, std::unique_ptr<MboSource> source, std::span<const StatusMsg> statuses,
              QueueReplayConfig config)
      : book_(&book),
        source_(std::move(source)),
        config_(config),
        gate_(statuses, config.instrument_id, config.trading_at_start),
        ledger_(config.latency, config.scale, stats_, config.reserve_live_orders,
                config.reserve_fills_per_advance),
        positions_(stats_) {
    if (config_.instrument_id == 0) {
      throw ReplayError("the queue engine fills one instrument and was given none");
    }
    matching_.reserve(config_.reserve_live_orders);
  }

  QueueReplay(const QueueReplay&) = delete;
  QueueReplay& operator=(const QueueReplay&) = delete;

  /// The order trades only in events after its arrival instant, not in one at
  /// it. Throws ReplayError on a duplicate id or a malformed order.
  void submit(const Order& order) {
    require_usable();
    const OrderLedger::Index index = ledger_.submit(order, now_);
    matching_.emplace_back();
    next_arrival_ = std::min(next_arrival_, ledger_[index].effective_live_ns);
  }

  void cancel(OrderId id) { cancel_at(id, now_ == kNotStarted ? 0 : now_); }

  /// An event at or after `request_ts_ns` plus the cancel latency does not
  /// fill the order.
  void cancel_at(OrderId id, std::int64_t request_ts_ns) {
    require_usable();
    ledger_.cancel_at(id, request_ts_ns, now_);
    next_cancel_ = std::min(next_cancel_, ledger_.view(id).effective_cancel_ns);
  }

  /// The fills decided by records captured in (previous cursor, ts_ns], valid
  /// until the next call. A fill is decided when its event closes, and an
  /// arrival when a later record is read, so both can trail the cursor. An
  /// order due after the last record stays pending.
  [[nodiscard]] std::span<const Fill> advance_to(std::int64_t ts_ns) {
    require_usable();
    if (ts_ns < now_) {
      throw ReplayError("advance_to is monotonic; an earlier instant is not a rewind");
    }
    ledger_.clear_fills();
    try {
      while (true) {
        if (!held_back_) {
          const MboMsg* rec = source_->next();
          if (rec == nullptr) {
            exhausted_ = true;
            break;
          }
          if (capture_of(*rec) > ts_ns) {
            stash_ = *rec;
            held_back_ = true;
            break;
          }
          on_record(*rec);
        } else {
          if (capture_of(stash_) > ts_ns) {
            break;
          }
          held_back_ = false;
          on_record(stash_);
        }
      }
      if (exhausted_) {
        if (event_open_) {
          abandon_event();
          ended_mid_event_ = true;
        }
        settle_at_end(ts_ns);
      }
    } catch (...) {
      poisoned_ = true;
      throw;
    }
    now_ = ts_ns;
    return ledger_.fills();
  }

  [[nodiscard]] std::int64_t now_ns() const noexcept { return now_; }

  [[nodiscard]] bool exhausted() const noexcept { return exhausted_; }

  [[nodiscard]] OrderView order(OrderId id) const { return ledger_.view(id); }

  [[nodiscard]] const QueueReplayConfig& config() const noexcept { return config_; }

  [[nodiscard]] const QueueReplayStats& stats() const noexcept { return stats_; }

  /// 0 means nothing ever said whether the instrument was trading.
  [[nodiscard]] std::size_t status_records() const noexcept { return gate_.records(); }

  /// Called with the book each order finds. It may only look: submitting,
  /// cancelling or advancing from inside it throws ReplayError.
  std::function<void(OrderId, const B&)> on_arrival;

  /// Called for each fill from an order that came to rest on ours, with the
  /// record that placed that order. It too may only look.
  std::function<void(OrderId, FillReason, const MboMsg&)> on_credit;

 private:
  using Index = OrderLedger::Index;

  struct Matching {
    QueuePositions::Slot slot = QueuePositions::kNoSlot;
    std::int64_t price = 0;
    std::uint64_t stamp = 0;
    bool armed = false;
    /// The event `reached` and `taken` are of; stale in any other.
    std::uint64_t event = 0;
    std::uint64_t reached = 0;
    std::uint64_t taken = 0;
  };

  struct Instant {
    std::int64_t ts_ns = 0;
    std::int64_t ts_event = 0;
    std::uint32_t sequence = 0;
  };

  struct Due {
    std::int64_t at = 0;
    Index index = 0;
    bool cancel = false;
  };

  struct Placement {
    MboMsg rec{};
    bool moved = false;
    std::int64_t from = 0;
    /// Numbered as `QueuePositions::Reach::print`.
    std::uint32_t next_print = 0;
  };

  static constexpr Index kEveryOrder = std::numeric_limits<Index>::max();

  [[nodiscard]] static std::int64_t capture_of(const MboMsg& rec) noexcept {
    return static_cast<std::int64_t>(rec.ts_recv);
  }

  [[nodiscard]] static std::int64_t venue_of(const MboMsg& rec) noexcept {
    return static_cast<std::int64_t>(rec.hd.ts_event);
  }

  [[nodiscard]] static Instant instant_of(const MboMsg& rec) noexcept {
    return Instant{capture_of(rec), venue_of(rec), rec.sequence};
  }

  [[nodiscard]] static std::uint32_t clamp_size(std::uint64_t lots) noexcept {
    return static_cast<std::uint32_t>(
        std::min<std::uint64_t>(lots, std::numeric_limits<std::uint32_t>::max()));
  }

  [[nodiscard]] static constexpr bool crosses(Side side, std::int64_t limit,
                                              std::int64_t price) noexcept {
    return side == Side::kBid ? price <= limit : price >= limit;
  }

  [[nodiscard]] static bool yet_to_arrive(const OrderLedger::Entry& e) noexcept {
    return e.status == OrderStatus::kPending && e.effective_cancel_ns > e.effective_live_ns;
  }

  // Only the capture clock can put a cancel inside an event: on the venue's,
  // an event's records share one instant.
  [[nodiscard]] bool cancelled_by(const OrderLedger::Entry& e,
                                  std::int64_t captured) const noexcept {
    return config_.arrival_clock == ArrivalClock::kCapture && e.effective_cancel_ns <= captured;
  }

  void require_usable() const {
    if (poisoned_) {
      throw ReplayError("replay was poisoned by a failure mid-stream and cannot advance");
    }
    if (looking_) {
      throw ReplayError("a hook is shown what the engine found and may only look at it");
    }
  }

  void on_record(const MboMsg& rec) {
    if (capture_of(rec) < last_capture_) {
      throw ReplayError("records are not monotone in ts_recv; the stream was reordered");
    }
    last_capture_ = capture_of(rec);
    last_sequence_ = rec.sequence;
    ++stats_.records;
    // A snapshot's records carry the instants of the orders it restates, days old.
    const bool snapshot = has_flag(rec, kFlagSnapshot);
    if (!snapshot) {
      last_venue_ = std::max(last_venue_, venue_of(rec));
    }
    if (rec.hd.instrument_id != config_.instrument_id) {
      book_->apply(rec);
      return;
    }
    const Action action = action_of(rec);
    if (snapshot) {
      if (action == Action::kClear) {
        // The gap this snapshot closes took the event's last record.
        if (event_open_) {
          abandon_event();
        }
        void_working(stats_.clear_voids);
      }
      book_->apply(rec);
      return;
    }
    if (!event_open_) {
      open_event(rec);
    }
    // After open_event, so that an order that arrived just before the clear
    // goes with the book it was on.
    if (action == Action::kClear) {
      void_working(stats_.clear_voids);
    }
    if (action == Action::kTrade && (is_undef_price(rec.price) || rec.size == 0)) {
      // An undefined price is the largest there is, and would elect every buy stop.
      ++stats_.unusable_prints;
    } else {
      if (continuous_) {
        observe(rec, action);
      }
      if (action == Action::kTrade) {
        last_print_ = rec.price;
        have_last_print_ = true;
      }
    }
    book_->apply(rec);
    if (is_event_boundary(rec)) {
      close_event(rec);
    }
  }

  // Orders arrive, leave and meet session changes only here, between events,
  // where the book is the venue's.
  void open_event(const MboMsg& first) {
    event_open_ = true;
    venue_now_ = std::max(venue_now_, venue_of(first));
    const Instant at = instant_of(first);
    pass_session_changes(venue_now_, kNever, at);
    const std::int64_t bound =
        config_.arrival_clock == ArrivalClock::kVenue ? venue_now_ : at.ts_ns;
    settle(bound, bound, gate_.trading(), at);
    continuous_ = gate_.continuous_at(venue_now_);
    if (continuous_) {
      ++stats_.events;
    }
  }

  void abandon_event() {
    event_open_ = false;
    ++stats_.unfinished_events;
    positions_.close_event([](const QueuePositions::Reach&, const MboMsg&) {});
    placements_.clear();
    aggressors_.clear();
    event_prints_ = 0;
  }

  // Cancels still land, but an order due after the last record, or inside an
  // event that never finished, would meet a market nobody recorded.
  void settle_at_end(std::int64_t bound) {
    const std::int64_t last =
        config_.arrival_clock == ArrivalClock::kVenue ? last_venue_ : last_capture_;
    std::int64_t covered = last == kNever ? kNever : last + 1;
    if (ended_mid_event_) {
      covered = kNotStarted;
    }
    const Instant at{last_capture_, last_venue_, last_sequence_};
    pass_session_changes(bound, covered, at);
    settle(std::min(bound, covered), bound, gate_.trading(), at);
  }

  /// An order due before a change met the session that change ended. That holds
  /// on the capture clock too: a status is captured no earlier than stamped.
  void pass_session_changes(std::int64_t before, std::int64_t covered, const Instant& at) {
    while (const std::optional<SessionGate::Change> change = gate_.take_change_before(before)) {
      settle(std::min(change->ts_event, covered), change->ts_event, !change->trading, at);
      if (!change->trading) {
        void_working(stats_.session_voids);
      }
    }
  }

  void settle(std::int64_t arrivals_before, std::int64_t cancels_through, bool trading,
              const Instant& at) {
    if (arrivals_before <= next_arrival_ && cancels_through < next_cancel_) {
      return;
    }
    due_.clear();
    for (const Index index : ledger_.working()) {
      const OrderLedger::Entry& e = ledger_[index];
      if (is_terminal(e.status)) {
        continue;
      }
      if (yet_to_arrive(e) && e.effective_live_ns < arrivals_before) {
        due_.push_back(Due{e.effective_live_ns, index, false});
      }
      if (e.effective_cancel_ns != kNever && e.effective_cancel_ns <= cancels_through) {
        due_.push_back(Due{e.effective_cancel_ns, index, true});
      }
    }
    std::sort(due_.begin(), due_.end(), [](const Due& a, const Due& b) {
      return std::tie(a.at, a.index, a.cancel) < std::tie(b.at, b.index, b.cancel);
    });
    for (const Due& due : due_) {
      OrderLedger::Entry& e = ledger_[due.index];
      if (is_terminal(e.status)) {
        continue;
      }
      if (due.cancel) {
        ledger_.apply_cancel(due.index);
        dirty_ = true;
      } else {
        arrive(due.index, trading, at);
      }
    }
    sweep();
    ledger_.compact();
    next_arrival_ = kNever;
    next_cancel_ = kNever;
    for (const Index index : ledger_.working()) {
      const OrderLedger::Entry& e = ledger_[index];
      if (yet_to_arrive(e)) {
        next_arrival_ = std::min(next_arrival_, e.effective_live_ns);
      }
      next_cancel_ = std::min(next_cancel_, e.effective_cancel_ns);
    }
  }

  void arrive(Index index, bool trading, const Instant& revealed) {
    if (!trading) {
      ledger_[index].status = OrderStatus::kRejected;
      ++stats_.session_rejects;
      return;
    }
    ++stats_.arrivals;
    OrderLedger::Entry& e = ledger_[index];
    if (on_arrival) {
      looking_ = true;
      on_arrival(e.order.id, *book_);
      looking_ = false;
    }
    // Known only once the revealing record is captured. An order sent behind the
    // cursor is shown a later book than it would have met, and its fill cannot
    // predate that book.
    Instant at = revealed;
    at.ts_ns = std::max(revealed.ts_ns, e.effective_live_ns);
    if (config_.arrival_clock == ArrivalClock::kVenue) {
      at.ts_event = std::max(e.effective_live_ns, closed_venue_);
    }
    switch (e.order.type) {
      case OrderType::kMarket: {
        const std::int64_t touch = touch_facing(e.order.side);
        if (is_undef_price(touch)) {
          e.status = OrderStatus::kRejected;
          ++stats_.market_rejects;
          return;
        }
        e.status = OrderStatus::kLive;
        take(index, protected_limit(e.order.side, touch), FillReason::kMarket, at);
        break;
      }
      case OrderType::kLimit:
        e.status = OrderStatus::kLive;
        take(index, e.limit_price, FillReason::kMarketableLimit, at);
        break;
      case OrderType::kStop:
      case OrderType::kStopLimit:
        if (have_last_print_ && elects(e.order.side, e.trigger_price, last_print_)) {
          ledger_.reject_stop(index);
          return;
        }
        e.status = OrderStatus::kLive;
        matching_[index].armed = true;
        armed_.push_back(index);
        break;
    }
  }

  [[nodiscard]] std::int64_t touch_facing(Side ours) const {
    return ours == Side::kBid ? book_->best_ask(config_.instrument_id)
                              : book_->best_bid(config_.instrument_id);
  }

  [[nodiscard]] std::int64_t protected_limit(Side ours, std::int64_t from) const {
    const std::int64_t level = config_.scale.to_ticks(from);
    const std::int64_t band = config_.protection.ticks();
    return config_.scale.to_price(ours == Side::kBid ? level + band : level - band);
  }

  /// Displayed depth only, so an order pays for levels that hidden quantity
  /// would have spared a real one.
  void take(Index index, std::int64_t limit, FillReason reason, const Instant& at) {
    OrderLedger::Entry& e = ledger_[index];
    const Side ours = e.order.side;
    const std::int64_t touch = touch_facing(ours);
    if (!is_undef_price(touch) && crosses(ours, limit, touch) && !cancelled_by(e, at.ts_ns)) {
      std::uint32_t depth = 0;
      for (const LevelView& level : ladder_view(*book_, config_.instrument_id, opposite(ours))) {
        if (e.remaining == 0 || !crosses(ours, limit, level.price)) {
          break;
        }
        // A book accepts an order of no lots.
        if (level.total == 0) {
          continue;
        }
        ++depth;
        Fill f;
        f.ts_ns = at.ts_ns;
        f.ts_event = at.ts_event;
        f.sequence = at.sequence;
        f.price = level.price;
        f.qty = static_cast<std::uint32_t>(std::min<std::uint64_t>(e.remaining, level.total));
        f.print_size = clamp_size(level.total);
        f.walk_level = depth;
        f.aggressor = ours;
        f.reason = reason;
        e.levels_walked = depth;
        ++stats_.walk_fills;
        stats_.walked_qty += f.qty;
        ledger_.fill(index, f);
        dirty_ = true;
      }
    }
    if (!is_terminal(e.status) && e.remaining != 0) {
      rest(index, limit);
    }
  }

  void rest(Index index, std::int64_t price) {
    OrderLedger::Entry& e = ledger_[index];
    Matching& m = matching_[index];
    const std::optional<LevelView> level =
        level_view(*book_, config_.instrument_id, e.order.side, price);
    e.queue_ahead_at_arrival = level ? level->total : 0;
    m.price = price;
    m.stamp = book_->last_stamp();
    m.slot = positions_.place(e.order.side, price, m.stamp, index);
    resting_.push_back(index);
  }

  void void_working(std::uint64_t& counter) {
    for (const std::vector<Index>* list : {&resting_, &armed_}) {
      for (const Index index : *list) {
        OrderLedger::Entry& e = ledger_[index];
        matching_[index].slot = QueuePositions::kNoSlot;
        matching_[index].armed = false;
        if (!is_terminal(e.status)) {
          e.status = OrderStatus::kVoided;
          ++counter;
        }
      }
    }
    resting_.clear();
    armed_.clear();
    elected_.clear();
    placements_.clear();
    positions_.clear();
    event_prints_ = 0;
  }

  /// An OCO sibling can be cancelled by a fill it had no part in, so this runs
  /// after every batch of fills.
  void sweep() {
    if (!dirty_) {
      return;
    }
    dirty_ = false;
    std::erase_if(resting_, [this](Index index) {
      if (!is_terminal(ledger_[index].status)) {
        return false;
      }
      positions_.remove(matching_[index].slot);
      matching_[index].slot = QueuePositions::kNoSlot;
      return true;
    });
    std::erase_if(armed_, [this](Index index) {
      return is_terminal(ledger_[index].status) || !matching_[index].armed;
    });
  }

  void observe(const MboMsg& rec, Action action) {
    switch (action) {
      case Action::kTrade:
        ++stats_.prints;
        // Orders of ours cannot arrive mid-event, so with none resting there is
        // nobody to credit.
        if (rec.order_id != 0 && !positions_.empty()) {
          aggressors_.push_back(rec.order_id);
        }
        for (const Index index : armed_) {
          elect(index, rec);
        }
        if (!positions_.empty()) {
          positions_.on_trade(rec);
          ++event_prints_;
        }
        break;
      case Action::kFill:
        if (!positions_.empty()) {
          positions_.on_fill(rec, [this, &rec] { return resting(rec.order_id); });
        }
        break;
      case Action::kModify:
        if (!positions_.empty()) {
          positions_.on_modify(rec, [this, &rec] { return resting(rec.order_id); });
        }
        note_placement(rec);
        break;
      case Action::kAdd:
        note_placement(rec);
        break;
      case Action::kCancel:
      case Action::kClear:
      case Action::kNone:
        break;
    }
  }

  [[nodiscard]] std::optional<RestingView> resting(std::uint64_t order_id) const {
    return resting_view(*book_, config_.instrument_id, order_id);
  }

  // Taken only at the event's close, from the book the electing trade left.
  void elect(Index index, const MboMsg& trade) {
    OrderLedger::Entry& e = ledger_[index];
    if (e.elected || is_terminal(e.status) || cancelled_by(e, capture_of(trade)) ||
        !elects(e.order.side, e.trigger_price, trade.price)) {
      return;
    }
    ledger_.elect(index, capture_of(trade), venue_of(trade));
    elected_.push_back(index);
  }

  /// For a modify, keeps the price it came from: orders of ours it already
  /// crossed there have had their turn.
  void note_placement(const MboMsg& rec) {
    const Side side = side_of(rec);
    if (!placeable(side, rec.order_id) || !(config_.credit_crossings || aggressed(rec.order_id))) {
      return;
    }
    const Side ours = opposite(side);
    const std::int64_t best = positions_.best(ours);
    if (is_undef_price(best) || !crosses(ours, best, rec.price)) {
      return;
    }
    Placement placement{rec, false, 0, event_prints_};
    if (action_of(rec) == Action::kModify) {
      const std::optional<RestingView> before = resting(rec.order_id);
      if (before && before->side == side) {
        placement.moved = true;
        placement.from = before->price;
      }
    }
    placements_.push_back(placement);
  }

  [[nodiscard]] bool aggressed(std::uint64_t order_id) const noexcept {
    return std::find(aggressors_.begin(), aggressors_.end(), order_id) != aggressors_.end();
  }

  void close_event(const MboMsg& last) {
    event_open_ = false;
    closed_venue_ = venue_now_;
    if (!continuous_) {
      return;
    }
    ++event_;
    if (!positions_.empty()) {
      fill_reached();
    }
    for (const Index index : elected_) {
      OrderLedger::Entry& e = ledger_[index];
      matching_[index].armed = false;
      dirty_ = true;
      // The fill is stamped with the event's last record, which the capture
      // clock can put after the cancel.
      if (is_terminal(e.status) || cancelled_by(e, capture_of(last))) {
        continue;
      }
      if (e.order.type == OrderType::kStop) {
        take(index, protected_limit(e.order.side, e.trigger_price), FillReason::kStopElected,
             instant_of(last));
      } else {
        take(index, e.limit_price, FillReason::kMarketableLimit, instant_of(last));
      }
    }
    elected_.clear();
    placements_.clear();
    aggressors_.clear();
    event_prints_ = 0;
    sweep();
  }

  // An event's lots are one supply, handed to our orders best price first and
  // then oldest first. What one takes is gone for the next, because the real
  // orders it was taken from would still be waiting ahead. `brought` is what
  // newly reached this order, `ours_ahead` what our orders ahead of it took.
  //
  // Two aggressors in one event are handed down as one, which can leave a lower
  // order short but never gives it more.
  [[nodiscard]] std::uint32_t claim(Index index, std::uint64_t brought, bool withdrawn,
                                    std::uint64_t& ours_ahead) {
    Matching& m = matching_[index];
    if (m.event != event_) {
      m.event = event_;
      m.reached = 0;
      m.taken = 0;
    }
    m.reached += brought;
    const OrderLedger::Entry& e = ledger_[index];
    const std::uint64_t spoken_for = m.taken + (config_.orders_share_queue ? ours_ahead : 0);
    std::uint64_t qty = 0;
    if (!withdrawn && !is_terminal(e.status) && m.reached > spoken_for) {
      qty = std::min<std::uint64_t>(e.remaining, m.reached - spoken_for);
    }
    m.taken += qty;
    ours_ahead += m.taken;
    return static_cast<std::uint32_t>(qty);
  }

  // An order that came to rest on ours is credited before the prints that
  // followed it, as the venue would have matched them.
  void fill_reached() {
    std::size_t next_placement = 0;
    const auto credit_placed_before = [&](std::uint32_t before) {
      while (next_placement < placements_.size() &&
             placements_[next_placement].next_print <= before) {
        credit(placements_[next_placement++]);
      }
    };
    std::uint32_t print = std::numeric_limits<std::uint32_t>::max();
    std::uint64_t ours_ahead = 0;
    positions_.close_event([&](const QueuePositions::Reach& reach, const MboMsg& trade) {
      if (reach.print != print) {
        print = reach.print;
        ours_ahead = 0;
        credit_placed_before(reach.print);
      }
      const auto index = static_cast<Index>(reach.tag);
      const OrderLedger::Entry& e = ledger_[index];
      Fill f;
      f.qty = claim(index, reach.quantity, cancelled_by(e, capture_of(trade)), ours_ahead);
      if (f.qty == 0) {
        return;
      }
      const Matching& m = matching_[index];
      if (reach.kind == QueuePositions::ReachKind::kAtPrice) {
        f.reason = FillReason::kQueueReached;
        ++stats_.queue_fills;
      } else {
        f.reason = e.elected ? FillReason::kStopLimitThrough : FillReason::kLimitThrough;
        ++stats_.through_fills;
        if (older_order_rests(e.order.side, m)) {
          ++stats_.through_with_visible_ahead;
        }
      }
      f.ts_ns = capture_of(trade);
      f.ts_event = venue_of(trade);
      f.sequence = trade.sequence;
      f.price = m.price;
      f.print_size = trade.size;
      f.aggressor = side_of(trade);
      ledger_.fill(index, f);
      dirty_ = true;
    });
    credit_placed_before(std::numeric_limits<std::uint32_t>::max());
  }

  /// A queue ascends by stamp, so its front decides.
  [[nodiscard]] bool older_order_rests(Side side, const Matching& m) const {
    const std::vector<std::uint64_t> queue =
        queue_view(*book_, config_.instrument_id, side, m.price);
    if (queue.empty()) {
      return false;
    }
    const std::optional<RestingView> front = resting(queue.front());
    return front && front->stamp <= m.stamp;
  }

  // Credited once, when the event that placed it closes. Its size after that is
  // what is left of it in a market ours was not in.
  void credit(const Placement& placement) {
    const MboMsg& placed = placement.rec;
    const Side side = side_of(placed);
    const Side ours = opposite(side);
    const std::optional<RestingView> now = resting(placed.order_id);
    if (!now || now->side != side || now->price != placed.price ||
        credited_.count({placed.order_id, kEveryOrder}) != 0) {
      return;
    }
    const FillReason reason =
        aggressed(placed.order_id) ? FillReason::kAggressorRested : FillReason::kCrossed;
    std::uint64_t ours_ahead = 0;
    bool credited = false;
    positions_.for_each_at_or_better(
        ours, placed.price, [&](QueuePositions::Slot, std::uint64_t tag) {
          const auto index = static_cast<Index>(tag);
          const bool had_its_turn =
              (placement.moved && crosses(ours, matching_[index].price, placement.from)) ||
              credited_.count({placed.order_id, index}) != 0;
          const bool withheld = had_its_turn || cancelled_by(ledger_[index], capture_of(placed));
          Fill f;
          f.qty = claim(index, had_its_turn ? 0 : now->size, withheld, ours_ahead);
          if (f.qty == 0) {
            return;
          }
          f.ts_ns = capture_of(placed);
          f.ts_event = venue_of(placed);
          f.sequence = placed.sequence;
          f.price = matching_[index].price;
          f.print_size = now->size;
          f.aggressor = side;
          f.reason = reason;
          ++(reason == FillReason::kCrossed ? stats_.cross_fills : stats_.remainder_fills);
          ledger_.fill(index, f);
          dirty_ = true;
          credited = true;
          if (!config_.orders_share_queue) {
            credited_.insert({placed.order_id, index});
          }
          if (on_credit) {
            looking_ = true;
            on_credit(ledger_[index].order.id, reason, placed);
            looking_ = false;
          }
        });
    if (credited && config_.orders_share_queue) {
      credited_.insert({placed.order_id, kEveryOrder});
    }
  }

  B* book_;
  std::unique_ptr<MboSource> source_;
  QueueReplayConfig config_;
  QueueReplayStats stats_{};
  SessionGate gate_;
  OrderLedger ledger_;
  QueuePositions positions_;

  /// Indexed as the ledger indexes its orders.
  std::vector<Matching> matching_;
  std::vector<Index> resting_;
  std::vector<Index> armed_;
  std::vector<Index> elected_;
  std::vector<Placement> placements_;
  std::vector<std::uint64_t> aggressors_;
  std::vector<Due> due_;
  /// Real orders already credited, each with the order of ours that had it, or
  /// `kEveryOrder` where ours share.
  std::set<std::pair<std::uint64_t, Index>> credited_;

  MboMsg stash_{};
  bool held_back_ = false;
  bool exhausted_ = false;
  bool poisoned_ = false;
  bool looking_ = false;
  bool event_open_ = false;
  bool ended_mid_event_ = false;
  bool continuous_ = false;
  bool dirty_ = false;
  bool have_last_print_ = false;
  std::int64_t last_print_ = 0;
  std::uint64_t event_ = 0;
  std::uint32_t event_prints_ = 0;
  std::int64_t now_ = kNotStarted;
  std::int64_t venue_now_ = kNotStarted;
  std::int64_t closed_venue_ = kNotStarted;  ///< of the last finished event
  std::int64_t last_venue_ = kNotStarted;
  std::int64_t last_capture_ = kNotStarted;
  std::uint32_t last_sequence_ = 0;
  std::int64_t next_arrival_ = kNever;
  std::int64_t next_cancel_ = kNever;
};

}  // namespace bookreplay

#endif  // BOOKREPLAY_QUEUE_REPLAY_HPP
