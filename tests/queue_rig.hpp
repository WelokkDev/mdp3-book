#ifndef BOOKREPLAY_TESTS_QUEUE_RIG_HPP
#define BOOKREPLAY_TESTS_QUEUE_RIG_HPP

#include "bookreplay/dbn.hpp"
#include "bookreplay/mbo_source.hpp"
#include "bookreplay/order.hpp"
#include "bookreplay/queue_replay.hpp"
#include "bookreplay/replay_invariants.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "book_types.hpp"
#include "toy_stream.hpp"

namespace bookreplay::testing {

inline constexpr std::int64_t kMs = 1'000'000;

/// An order arriving then is in time for the next event and for none before.
[[nodiscard]] inline std::int64_t before_next(const StreamBuilder& s) {
  return static_cast<std::int64_t>(s.next_ts_event()) - 1;
}

[[nodiscard]] constexpr std::int64_t ticks(std::int64_t whole, std::int64_t quarters = 0) {
  return whole * 4 + quarters;
}

[[nodiscard]] inline Order limit_order(OrderId id, Side side, std::int64_t limit_ticks,
                                       std::uint32_t qty, std::int64_t live_ns) {
  Order o;
  o.id = id;
  o.type = OrderType::kLimit;
  o.side = side;
  o.qty = qty;
  o.limit_ticks = limit_ticks;
  o.live_from_ns = live_ns;
  return o;
}

[[nodiscard]] inline Order market_order(OrderId id, Side side, std::uint32_t qty,
                                        std::int64_t live_ns) {
  Order o;
  o.id = id;
  o.type = OrderType::kMarket;
  o.side = side;
  o.qty = qty;
  o.live_from_ns = live_ns;
  return o;
}

[[nodiscard]] inline Order stop_order(OrderId id, Side side, std::int64_t trigger_ticks,
                                      std::uint32_t qty, std::int64_t live_ns) {
  Order o;
  o.id = id;
  o.type = OrderType::kStop;
  o.side = side;
  o.qty = qty;
  o.trigger_ticks = trigger_ticks;
  o.live_from_ns = live_ns;
  return o;
}

[[nodiscard]] inline Order stop_limit_order(OrderId id, Side side, std::int64_t trigger_ticks,
                                            std::int64_t limit_ticks, std::uint32_t qty,
                                            std::int64_t live_ns) {
  Order o = stop_order(id, side, trigger_ticks, qty, live_ns);
  o.type = OrderType::kStopLimit;
  o.limit_ticks = limit_ticks;
  return o;
}

[[nodiscard]] inline QueueReplayConfig queue_config(std::int64_t entry_ns = 0,
                                                    std::int64_t cancel_ns = 0) {
  return QueueReplayConfig{.latency = Latency{entry_ns, 0, cancel_ns},
                           .scale = TickScale{kTick},
                           .protection = ProtectionBand{2},
                           .instrument_id = StreamBuilder{}.instrument_id(),
                           .trading_at_start = true};
}

template <typename B>
class QueueRig {
 public:
  using Engine = QueueReplay<B>;

  explicit QueueRig(std::vector<MboMsg> records, QueueReplayConfig config = queue_config(),
                    std::vector<StatusMsg> statuses = {})
      : records_(as_events(std::move(records))),
        statuses_(std::move(statuses)),
        book_(make_book<B>()),
        engine_(book_, std::make_unique<MboSpanSource>(records_), statuses_, config),
        harness_(engine_, config.latency,
                 {.live_window_on_ts_event = config.arrival_clock == ArrivalClock::kVenue}) {}

  explicit QueueRig(const StreamBuilder& stream, QueueReplayConfig config = queue_config(),
                    std::vector<StatusMsg> statuses = {})
      : QueueRig(stream.records(), config, std::move(statuses)) {}

  void submit(const Order& order) { harness_.submit(order); }

  void cancel_at(OrderId id, std::int64_t request_ts_ns) { harness_.cancel_at(id, request_ts_ns); }

  [[nodiscard]] std::vector<Fill> run(std::int64_t to = kNever) {
    const std::span<const Fill> fills = harness_.advance_to(to);
    return {fills.begin(), fills.end()};
  }

  [[nodiscard]] Engine& engine() noexcept { return engine_; }

  [[nodiscard]] OrderView order(OrderId id) const { return engine_.order(id); }

  [[nodiscard]] const QueueReplayStats& stats() const noexcept { return engine_.stats(); }

  [[nodiscard]] const std::vector<MboMsg>& records() const noexcept { return records_; }

  [[nodiscard]] const MboMsg& first(Action action) const {
    for (const MboMsg& rec : records_) {
      if (action_of(rec) == action) {
        return rec;
      }
    }
    throw std::logic_error("the stream holds no record of that action");
  }

  [[nodiscard]] bool clean() const noexcept { return harness_.ok(); }

 private:
  std::vector<MboMsg> records_;
  std::vector<StatusMsg> statuses_;
  B book_;
  Engine engine_;
  ReplayHarness<Engine> harness_;
};

}  // namespace bookreplay::testing

#endif  // BOOKREPLAY_TESTS_QUEUE_RIG_HPP
