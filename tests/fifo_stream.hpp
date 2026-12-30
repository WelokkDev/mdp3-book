// A made-up MBO stream that a venue matching first in, first out could have
// published. `synthetic_stream` and `rough_stream` fill whichever order they
// pick, which is no use to a test that asks who was filled first.
//
// The venue's awkward habits are in it too: icebergs refreshed at their old
// size, orders withdrawn unfilled as the aggressor reaches them or just behind
// the last fill, and aggressors that rest what they have left.

#ifndef BOOKREPLAY_TESTS_FIFO_STREAM_HPP
#define BOOKREPLAY_TESTS_FIFO_STREAM_HPP

#include "bookreplay/dbn.hpp"
#include "bookreplay/order.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <iterator>
#include <map>
#include <utility>
#include <vector>

#include "synthetic_stream.hpp"
#include "toy_stream.hpp"

namespace bookreplay::testing {

[[nodiscard]] inline std::vector<MboMsg> fifo_stream(std::size_t events, std::uint64_t seed = 1) {
  struct Resting {
    std::uint64_t id;
    std::uint32_t size;
  };

  using Queue = std::deque<Resting>;
  using Ladder = std::map<std::int64_t, Queue>;

  constexpr std::int64_t kCentre = 29000 * 4;

  SplitMix64 rng{seed};
  StreamBuilder s;
  Ladder bids;
  Ladder asks;
  std::uint64_t next_id = 1;

  const auto price = [](std::int64_t tick) { return tick * kTick; };
  const auto lots = [&rng] { return static_cast<std::uint32_t>(1 + rng.below(9)); };
  const auto best_bid = [&bids] { return bids.empty() ? kCentre - 20 : bids.rbegin()->first; };
  const auto best_ask = [&asks] { return asks.empty() ? kCentre + 20 : asks.begin()->first; };
  // Never through the other side's touch, so the book stays uncrossed.
  const auto resting_tick = [&](Side side) {
    const auto away = static_cast<std::int64_t>(rng.below(6));
    return side == Side::kBid ? best_ask() - 1 - away : best_bid() + 1 + away;
  };
  const auto pick = [&rng](Ladder& ladder) {
    auto level = ladder.begin();
    std::advance(level, static_cast<std::ptrdiff_t>(rng.below(ladder.size())));
    return level;
  };

  for (std::size_t event = 0; event < events; ++event) {
    const std::uint64_t roll = rng.below(100);
    const Side side = rng.below(2) == 0 ? Side::kBid : Side::kAsk;
    Ladder& ladder = side == Side::kBid ? bids : asks;
    const bool thin = bids.size() < 3 || asks.size() < 3;

    if (thin || roll < 40) {
      const std::int64_t tick = resting_tick(side);
      const Resting order{next_id++, lots()};
      s.add(order.id, side, price(tick), order.size).last();
      ladder[tick].push_back(order);
      continue;
    }

    if (roll < 58) {
      const auto level = pick(ladder);
      Queue& queue = level->second;
      const auto at = queue.begin() + static_cast<std::ptrdiff_t>(rng.below(queue.size()));
      s.cancel(at->id, side, price(level->first), at->size).last();
      queue.erase(at);
      if (queue.empty()) {
        ladder.erase(level);
      }
      continue;
    }

    if (roll < 75) {
      const auto level = pick(ladder);
      Queue& queue = level->second;
      const auto at = queue.begin() + static_cast<std::ptrdiff_t>(rng.below(queue.size()));
      Resting order = *at;
      const std::uint64_t change = rng.below(3);
      if (change == 0 && order.size > 1) {
        order.size -= static_cast<std::uint32_t>(1 + rng.below(order.size - 1));
        s.modify(order.id, side, price(level->first), order.size).last();
        *at = order;
        continue;
      }
      std::int64_t tick = level->first;
      if (change == 1) {
        order.size += lots();
      } else {
        tick = resting_tick(side);
        // An M that changes nothing keeps its place, which is not a move.
        if (tick == level->first) {
          continue;
        }
      }
      s.modify(order.id, side, price(tick), order.size).last();
      queue.erase(at);
      if (queue.empty()) {
        ladder.erase(level);
      }
      ladder[tick].push_back(order);
      continue;
    }

    // Every print and fill is written before any change to the book, as the
    // venue writes them.
    const Side aggressor = opposite(side);
    const std::uint64_t aggressor_id = next_id++;
    auto remaining = static_cast<std::uint32_t>(1 + rng.below(14));
    std::vector<std::pair<Resting, std::int64_t>> removed;
    std::vector<std::pair<Resting, std::int64_t>> refreshed;
    std::vector<std::pair<Resting, std::int64_t>> reduced;
    bool wrote = false;
    bool traded_at_all = false;
    std::int64_t stopped_at = 0;
    for (int levels = 0; levels < 3 && remaining > 0 && !ladder.empty(); ++levels) {
      const auto level = side == Side::kBid ? std::prev(ladder.end()) : ladder.begin();
      const std::int64_t tick = level->first;
      stopped_at = tick;
      Queue& queue = level->second;
      std::vector<Resting> filled;
      std::uint32_t traded = 0;
      bool front_part_filled = false;
      while (remaining > 0 && !queue.empty()) {
        Resting& front = queue.front();
        // Self-match prevention: withdrawn, not filled.
        if (rng.below(40) == 0) {
          removed.emplace_back(front, tick);
          queue.pop_front();
          continue;
        }
        const std::uint32_t take = remaining < front.size ? remaining : front.size;
        filled.push_back(Resting{front.id, take});
        traded += take;
        remaining -= take;
        if (take < front.size) {
          front.size -= take;
          reduced.emplace_back(front, tick);
          front_part_filled = true;
        } else if (remaining == 0 && rng.below(4) == 0) {
          // The aggressor's last lot emptied an iceberg's tranche.
          refreshed.emplace_back(front, tick);
          queue.pop_front();
        } else {
          removed.emplace_back(front, tick);
          queue.pop_front();
        }
      }
      if (traded != 0) {
        s.trade(aggressor, price(tick), traded).aggressor(aggressor_id);
        for (const Resting& f : filled) {
          s.fill(f.id, side, price(tick), f.size);
        }
        wrote = true;
        traded_at_all = true;
      }
      // Self-match prevention again, past what the print shows.
      if (remaining == 0 && !queue.empty() && !front_part_filled && refreshed.empty() &&
          rng.below(25) == 0) {
        removed.emplace_back(queue.front(), tick);
        queue.pop_front();
      }
      if (!queue.empty()) {
        break;
      }
      ladder.erase(level);
    }
    for (const auto& [order, tick] : removed) {
      s.cancel(order.id, side, price(tick), order.size);
      wrote = true;
    }
    for (const auto& [order, tick] : reduced) {
      s.modify(order.id, side, price(tick), order.size);
    }
    for (const auto& [order, tick] : refreshed) {
      s.modify(order.id, side, price(tick), order.size);
      ladder[tick].push_back(order);
    }
    // With lots left it emptied the last level it reached, so this crosses nothing.
    if (traded_at_all && remaining > 0 && rng.below(2) == 0) {
      const Resting rest{aggressor_id, remaining};
      s.add(rest.id, aggressor, price(stopped_at), rest.size);
      (aggressor == Side::kBid ? bids : asks)[stopped_at].push_back(rest);
    }
    if (wrote) {
      s.last();
    }
  }
  return s.records();
}

}  // namespace bookreplay::testing

#endif  // BOOKREPLAY_TESTS_FIFO_STREAM_HPP
