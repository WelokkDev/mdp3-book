// Runs a script of orders through one of the two fill engines: `Replay`, which
// sees only the prints, or `QueueReplay`, which rebuilds the book and fills an
// order from its place in the queue.

#include "bookreplay/dbn.hpp"
#include "bookreplay/dbn_reader.hpp"
#include "bookreplay/definition.hpp"
#include "bookreplay/mbo_source.hpp"
#include "bookreplay/naked_window.hpp"
#include "bookreplay/order.hpp"
#include "bookreplay/queue_replay.hpp"
#include "bookreplay/replay.hpp"
#include "bookreplay/trade_source.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "books.hpp"
#include "cli.hpp"
#include "reports.hpp"
#include "session.hpp"

namespace {

using namespace bookreplay;
using namespace bookreplay::tools;

enum class Engine : std::uint8_t { kTrades, kQueue };

struct Options {
  std::string path;
  std::string definition_path;
  std::string status_path;
  std::string orders_path;
  Engine engine = Engine::kTrades;
  BookChoice book = BookChoice::kReference;
  ArrivalClock clock = ArrivalClock::kVenue;
  std::int64_t entry_ns = -1;
  std::int64_t arm_ns = -1;
  std::int64_t cancel_ns = -1;
  std::int64_t protection_ticks = -1;
  std::int64_t stop_ticks = 0;
  std::uint32_t instrument_id = kAnyInstrument;
  std::size_t reserve_fills = 4096;
  std::vector<std::int64_t> sweep;
  bool naked_window = false;
  bool stats = false;
  bool full_remaining = false;
  bool both_sides = false;
  bool credit_crossings = false;
};

int usage() {
  std::fprintf(
      stderr,
      "usage: replay_demo FILE.dbn[.zst] --definition FILE.dbn[.zst] --instrument N\n"
      "                   --entry-ns N --arm-ns N --cancel-ns N [--orders FILE.tsv]\n"
      "                   [--reserve-fills N] [--full-remaining] [--both-sides] [--stats]\n"
      "                   [--sweep-entry-ns a,b,c | --naked-window --stop-ticks N]\n"
      "                   [--engine trades]\n"
      "       replay_demo FILE.mbo.dbn[.zst] --engine queue --status FILE.dbn[.zst]\n"
      "                   --protection-ticks N [--book reference|fast] [--clock venue|capture]\n"
      "                   [--credit-crossings]\n"
      "                   and the options above, but for --full-remaining and --both-sides\n"
      "\n"
      "order script columns, whitespace separated, '#' comments:\n"
      "  live_from_ns id type side qty [trigger_ticks [limit_ticks [oco [latency]]]]\n"
      "  type    market|limit|stop|stop_limit\n"
      "  side    bid|ask\n"
      "  latency entry|arm, default entry\n");
  return 2;
}

bool parse_type(const std::string& text, OrderType& out) {
  if (text == "market") {
    out = OrderType::kMarket;
  } else if (text == "limit") {
    out = OrderType::kLimit;
  } else if (text == "stop") {
    out = OrderType::kStop;
  } else if (text == "stop_limit") {
    out = OrderType::kStopLimit;
  } else {
    return false;
  }
  return true;
}

bool parse_side(const std::string& text, Side& out) {
  if (text == "bid") {
    out = Side::kBid;
  } else if (text == "ask") {
    out = Side::kAsk;
  } else {
    return false;
  }
  return true;
}

bool parse_latency(const std::string& text, LatencyClass& out) {
  if (text == "entry") {
    out = LatencyClass::kOrderEntry;
  } else if (text == "arm") {
    out = LatencyClass::kProtectionArm;
  } else {
    return false;
  }
  return true;
}

[[noreturn]] void bad_line(std::size_t line_no, const std::string& what) {
  throw ReplayError("order script line " + std::to_string(line_no) + ": " + what);
}

std::vector<std::string> split_fields(const std::string& line) {
  std::istringstream stream{line};
  std::vector<std::string> fields;
  std::string field;
  while (stream >> field) {
    fields.push_back(field);
  }
  return fields;
}

std::vector<Order> read_orders(const std::string& path) {
  std::ifstream file{path};
  if (!file) {
    throw ReplayError("cannot open the order script");
  }

  std::vector<Order> orders;
  std::string line;
  std::size_t line_no = 0;
  while (std::getline(file, line)) {
    ++line_no;
    const std::size_t hash = line.find('#');
    if (hash != std::string::npos) {
      line.resize(hash);
    }

    const std::vector<std::string> fields = split_fields(line);
    if (fields.empty()) {
      continue;
    }
    if (fields.size() < 5 || fields.size() > 9) {
      bad_line(line_no, "needs five to nine fields, found " + std::to_string(fields.size()));
    }

    Order o;
    if (!parse_i64(fields[0].c_str(), o.live_from_ns)) {
      bad_line(line_no, "live_from_ns is not an integer");
    }
    if (!parse_u64(fields[1].c_str(), o.id)) {
      bad_line(line_no, "id is not an unsigned integer");
    }
    if (!parse_type(fields[2], o.type)) {
      bad_line(line_no, "unknown order type '" + fields[2] + "'");
    }
    if (!parse_side(fields[3], o.side)) {
      bad_line(line_no, "unknown side '" + fields[3] + "'");
    }
    if (!parse_u32(fields[4].c_str(), o.qty)) {
      bad_line(line_no, "qty is not an unsigned 32-bit integer");
    }
    if (fields.size() > 5 && !parse_i64(fields[5].c_str(), o.trigger_ticks)) {
      bad_line(line_no, "trigger_ticks is not an integer");
    }
    if (fields.size() > 6 && !parse_i64(fields[6].c_str(), o.limit_ticks)) {
      bad_line(line_no, "limit_ticks is not an integer");
    }
    if (fields.size() > 7 && !parse_u32(fields[7].c_str(), o.oco_group)) {
      bad_line(line_no, "oco is not an unsigned 32-bit integer");
    }
    if (fields.size() > 8 && !parse_latency(fields[8], o.latency)) {
      bad_line(line_no, "latency is neither 'entry' nor 'arm'");
    }
    orders.push_back(o);
  }
  return orders;
}

void print_fills(std::span<const Fill> fills, bool with_walk_level) {
  std::string out = fill_columns(with_walk_level);
  out += '\n';
  for (const Fill& f : fills) {
    append_fill(out, f, with_walk_level);
    out += '\n';
  }
  std::fwrite(out.data(), 1, out.size(), stdout);
}

std::unique_ptr<TradeSource> open_source(const Options& opts) {
  TradeSourceOptions source_opts;
  source_opts.instrument_id = opts.instrument_id;
  return std::make_unique<DbnTradeSource>(std::filesystem::path{opts.path}, source_opts);
}

ReplayConfig make_config(const Options& opts, TickScale scale, std::int64_t entry_ns) {
  ReplayConfig config{.latency = Latency{entry_ns, opts.arm_ns, opts.cancel_ns}, .scale = scale};
  config.reserve_fills_per_advance = opts.reserve_fills;
  if (opts.full_remaining) {
    config.fill_size = FillSizePolicy::kFullRemaining;
  }
  if (opts.both_sides) {
    config.no_aggressor = NoAggressorPolicy::kBothSides;
  }
  return config;
}

void stat_row(const char* label, const char* name, std::uint64_t value) {
  std::fprintf(stderr, "%s%s\t%llu\n", label, name, static_cast<unsigned long long>(value));
}

/// Counters go to stderr so stdout carries exactly one table, whichever the
/// report mode is.
void print_source_stats(const TradeSourceStats& s, const char* label) {
  const auto row = [label](const char* name, std::uint64_t value) { stat_row(label, name, value); };
  row("records", s.records);
  row("ticks", s.ticks);
  row("skipped_non_trade", s.skipped_non_trade);
  row("skipped_other_instrument", s.skipped_other_instrument);
  row("undef_price", s.undef_price);
  row("zero_size", s.zero_size);
  row("bad_ts_recv", s.bad_ts_recv);
  row("no_aggressor", s.no_aggressor);
  row("source_reconciles", s.reconciles());
}

void print_replay_stats(const ReplayStats& r, const char* label) {
  const auto row = [label](const char* name, std::uint64_t value) { stat_row(label, name, value); };
  row("elections", r.elections);
  row("stop_entry_rejects", r.stop_entry_rejects);
  row("fills", r.fills);
  row("partial_fills", r.partial_fills);
  row("oco_reductions", r.oco_reductions);
  row("oco_cancels", r.oco_cancels);
  row("cancels_applied", r.cancels_applied);
  row("no_aggressor_passive_skips", r.no_aggressor_passive_skips);
  row("tick_charged_qty", r.tick_charged_qty);
  row("late_arm_orders", r.late_arm_orders);
  row("reallocations", r.reallocations);
}

std::vector<Fill> run_once(const Options& opts, TickScale scale, std::int64_t entry_ns,
                           std::unique_ptr<TradeSource> source, const std::vector<Order>& orders,
                           bool report_stats) {
  Replay replay{std::move(source), make_config(opts, scale, entry_ns)};
  for (const Order& o : orders) {
    replay.submit(o);
  }
  const std::span<const Fill> fills = replay.advance_to(kNever);
  const std::vector<Fill> out{fills.begin(), fills.end()};
  if (report_stats) {
    print_source_stats(replay.source_stats(), "");
    print_replay_stats(replay.stats(), "");
  }
  return out;
}

void print_queue_stats(const QueueReplayStats& q, const char* label) {
  each_queue_stat(q,
                  [label](const char* name, std::uint64_t value) { stat_row(label, name, value); });
}

template <typename B>
std::vector<Fill> run_queue(B& book, const Options& opts, TickScale scale, std::int64_t entry_ns,
                            std::span<const StatusMsg> statuses, const std::vector<Order>& orders,
                            const char* stats_label) {
  QueueReplayConfig config{.latency = Latency{entry_ns, opts.arm_ns, opts.cancel_ns},
                           .scale = scale,
                           .protection = ProtectionBand{opts.protection_ticks},
                           .instrument_id = opts.instrument_id};
  config.arrival_clock = opts.clock;
  config.credit_crossings = opts.credit_crossings;
  config.reserve_fills_per_advance = opts.reserve_fills;
  QueueReplay<B> replay{book, std::make_unique<DbnMboSource>(std::filesystem::path{opts.path}),
                        statuses, config};
  for (const Order& o : orders) {
    replay.submit(o);
  }
  const std::span<const Fill> fills = replay.advance_to(kNever);
  const std::vector<Fill> out{fills.begin(), fills.end()};
  if (replay.status_records() == 0) {
    std::fputs(
        "replay_demo: the status file never describes this instrument, so nothing could rest\n",
        stderr);
  }
  if (stats_label != nullptr) {
    print_queue_stats(replay.stats(), stats_label);
  }
  return out;
}

std::vector<Fill> run_queue_once(const Options& opts, TickScale scale, std::int64_t entry_ns,
                                 const InstrumentCatalog& catalog,
                                 std::span<const StatusMsg> statuses,
                                 const std::vector<Order>& orders, const char* stats_label) {
  return with_book(opts.book, catalog, [&](auto& book) {
    return run_queue(book, opts, scale, entry_ns, statuses, orders, stats_label);
  });
}

void print_sweep_header() {
  std::printf("entry_ns\tfills\tfilled_qty\tfirst_fill_ts\tlast_fill_ts\n");
}

void print_sweep_row(std::int64_t entry_ns, std::span<const Fill> fills) {
  std::uint64_t qty = 0;
  for (const Fill& f : fills) {
    qty += f.qty;
  }
  std::printf("%lld\t%zu\t%llu\t%lld\t%lld\n", static_cast<long long>(entry_ns), fills.size(),
              static_cast<unsigned long long>(qty),
              static_cast<long long>(fills.empty() ? 0 : fills.front().ts_ns),
              static_cast<long long>(fills.empty() ? 0 : fills.back().ts_ns));
}

int run_queue_sweep(const Options& opts, TickScale scale, const InstrumentCatalog& catalog,
                    std::span<const StatusMsg> statuses, const std::vector<Order>& orders) {
  print_sweep_header();
  for (const std::int64_t entry_ns : opts.sweep) {
    const std::string label = std::to_string(entry_ns) + "\t";
    print_sweep_row(entry_ns, run_queue_once(opts, scale, entry_ns, catalog, statuses, orders,
                                             opts.stats ? label.c_str() : nullptr));
  }
  return 0;
}

int run_sweep(const Options& opts, TickScale scale, const std::vector<Order>& orders) {
  std::unique_ptr<TradeSource> source = open_source(opts);
  const std::vector<Tick> day = collect(*source);
  std::fprintf(stderr, "decoded %zu prints once for %zu latency points\n", day.size(),
               opts.sweep.size());
  if (opts.stats) {
    print_source_stats(source->stats(), "");
  }

  print_sweep_header();
  for (const std::int64_t entry_ns : opts.sweep) {
    Replay replay{std::make_unique<TickSpanSource>(day), make_config(opts, scale, entry_ns)};
    for (const Order& o : orders) {
      replay.submit(o);
    }
    const std::span<const Fill> fills = replay.advance_to(kNever);
    print_sweep_row(entry_ns, fills);
    if (opts.stats) {
      const std::string label = std::to_string(entry_ns) + "\t";
      print_replay_stats(replay.stats(), label.c_str());
    }
  }
  return 0;
}

/// `distance` is positive, which keeps both bounds from overflowing.
[[nodiscard]] std::int64_t stop_price(const Fill& entry, std::int64_t distance) {
  constexpr std::int64_t kWireLimit = kUndefPrice - 1;
  const bool is_long = entry.side == Side::kBid;
  if (is_long ? entry.price < distance - kWireLimit : entry.price > kWireLimit - distance) {
    throw ReplayError("the stop does not fit a wire price");
  }
  return is_long ? entry.price - distance : entry.price + distance;
}

int run_naked_window(const Options& opts, TickScale scale, const std::vector<Fill>& fills) {
  const std::int64_t stop_distance = scale.to_price(opts.stop_ticks);
  std::vector<NakedWindowQuery> queries;
  queries.reserve(fills.size());
  for (const Fill& f : fills) {
    NakedWindowQuery q;
    q.entry_fill_ts = f.ts_ns;
    q.window_ns = opts.arm_ns;
    q.entry_price = f.price;
    q.position_side = f.side;
    q.stop_price = stop_price(f, stop_distance);
    queries.push_back(q);
  }

  std::unique_ptr<TradeSource> source = open_source(opts);
  NakedWindowScan scan{scale, queries.size() + 1};
  const std::vector<NakedWindowResult> results = scan.run(*source, queries);

  std::printf(
      "entry_ts\tentry_price\tstop_price\twindow_end\tticks\tvolume\tstop_reached\tfirst_reach_ts\t"
      "mae_ticks\n");
  for (std::size_t i = 0; i < results.size(); ++i) {
    const NakedWindowResult& r = results[i];
    std::printf("%lld\t%lld\t%lld\t%lld\t%llu\t%llu\t%d\t%lld\t%lld\n",
                static_cast<long long>(queries[i].entry_fill_ts),
                static_cast<long long>(queries[i].entry_price),
                static_cast<long long>(queries[i].stop_price),
                static_cast<long long>(r.window_end_ns), static_cast<unsigned long long>(r.ticks),
                static_cast<unsigned long long>(r.volume), r.stop_reached ? 1 : 0,
                static_cast<long long>(r.stop_reached ? r.first_reach_ts : 0),
                static_cast<long long>(r.mae_ticks));
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    return usage();
  }

  Options opts;
  opts.path = argv[1];
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    const bool has_value = i + 1 < argc;
    if (arg == "--definition" && has_value) {
      opts.definition_path = argv[++i];
    } else if (arg == "--entry-ns" && has_value) {
      if (!parse_i64(argv[++i], opts.entry_ns)) {
        return usage();
      }
    } else if (arg == "--arm-ns" && has_value) {
      if (!parse_i64(argv[++i], opts.arm_ns)) {
        return usage();
      }
    } else if (arg == "--cancel-ns" && has_value) {
      if (!parse_i64(argv[++i], opts.cancel_ns)) {
        return usage();
      }
    } else if (arg == "--stop-ticks" && has_value) {
      if (!parse_i64(argv[++i], opts.stop_ticks)) {
        return usage();
      }
    } else if (arg == "--protection-ticks" && has_value) {
      if (!parse_i64(argv[++i], opts.protection_ticks) || opts.protection_ticks < 0) {
        return usage();
      }
    } else if (arg == "--status" && has_value) {
      opts.status_path = argv[++i];
    } else if (arg == "--engine" && has_value) {
      const char* name = argv[++i];
      if (std::strcmp(name, "queue") == 0) {
        opts.engine = Engine::kQueue;
      } else if (std::strcmp(name, "trades") == 0) {
        opts.engine = Engine::kTrades;
      } else {
        return usage();
      }
    } else if (arg == "--book" && has_value) {
      if (!parse_book(argv[++i], opts.book)) {
        return usage();
      }
    } else if (arg == "--clock" && has_value) {
      const char* name = argv[++i];
      if (std::strcmp(name, "capture") == 0) {
        opts.clock = ArrivalClock::kCapture;
      } else if (std::strcmp(name, "venue") == 0) {
        opts.clock = ArrivalClock::kVenue;
      } else {
        return usage();
      }
    } else if (arg == "--instrument" && has_value) {
      if (!parse_u32(argv[++i], opts.instrument_id)) {
        return usage();
      }
    } else if (arg == "--reserve-fills" && has_value) {
      std::int64_t value = 0;
      if (!parse_i64(argv[++i], value) || value < 1) {
        return usage();
      }
      opts.reserve_fills = static_cast<std::size_t>(value);
    } else if (arg == "--orders" && has_value) {
      opts.orders_path = argv[++i];
    } else if (arg == "--sweep-entry-ns" && has_value) {
      if (!parse_i64_list(argv[++i], opts.sweep)) {
        return usage();
      }
    } else if (arg == "--naked-window") {
      opts.naked_window = true;
    } else if (arg == "--stats") {
      opts.stats = true;
    } else if (arg == "--full-remaining") {
      opts.full_remaining = true;
    } else if (arg == "--both-sides") {
      opts.both_sides = true;
    } else if (arg == "--credit-crossings") {
      opts.credit_crossings = true;
    } else {
      return usage();
    }
  }

  if (opts.definition_path.empty() || opts.instrument_id == kAnyInstrument) {
    std::fprintf(stderr,
                 "replay_demo: --definition and --instrument are both required; the tick comes "
                 "from the catalog\n");
    return usage();
  }
  if (opts.entry_ns < 0 || opts.arm_ns < 0 || opts.cancel_ns < 0) {
    return usage();
  }
  if (!opts.sweep.empty() && opts.naked_window) {
    std::fprintf(stderr, "replay_demo: --sweep-entry-ns and --naked-window are separate reports\n");
    return usage();
  }
  if (opts.naked_window && opts.stop_ticks <= 0) {
    std::fprintf(stderr, "replay_demo: --naked-window needs --stop-ticks above zero\n");
    return usage();
  }
  if (!opts.naked_window && opts.stop_ticks != 0) {
    std::fprintf(stderr, "replay_demo: --stop-ticks only means something with --naked-window\n");
    return usage();
  }
  const bool queue = opts.engine == Engine::kQueue;
  if (queue && (opts.status_path.empty() || opts.protection_ticks < 0)) {
    std::fprintf(stderr,
                 "replay_demo: --engine queue needs --status, which says when an order can "
                 "rest, and --protection-ticks, which has no default\n");
    return usage();
  }
  if (queue && (opts.full_remaining || opts.both_sides)) {
    std::fprintf(stderr,
                 "replay_demo: --full-remaining and --both-sides are the trades-only engine's "
                 "guesses; the queue engine reads both from the book\n");
    return usage();
  }
  if (!queue && (!opts.status_path.empty() || opts.protection_ticks >= 0 ||
                 opts.book != BookChoice::kReference || opts.clock != ArrivalClock::kVenue ||
                 opts.credit_crossings)) {
    std::fprintf(stderr,
                 "replay_demo: --status, --protection-ticks, --book, --clock and "
                 "--credit-crossings belong to --engine queue\n");
    return usage();
  }

  try {
    DbnReader definitions{std::filesystem::path{opts.definition_path}};
    require_definitions_for(definitions.metadata(),
                            DbnReader{std::filesystem::path{opts.path}}.metadata());
    const InstrumentCatalog catalog = read_definitions(definitions);
    const InstrumentDefinition& instrument = definition_of(catalog, opts.instrument_id);
    const TickScale scale = instrument.tick_scale();
    std::fprintf(stderr, "instrument %u %s %s tick %lld\n", instrument.instrument_id,
                 instrument.raw_symbol.c_str(), instrument_class_name(instrument.instrument_class),
                 static_cast<long long>(scale.tick_size()));

    const std::vector<Order> orders =
        opts.orders_path.empty() ? std::vector<Order>{} : read_orders(opts.orders_path);

    std::vector<StatusMsg> statuses;
    if (queue) {
      require_fifo(instrument);
      statuses =
          read_status(opts.status_path, DbnReader{std::filesystem::path{opts.path}}.metadata());
    }

    if (!opts.sweep.empty()) {
      return queue ? run_queue_sweep(opts, scale, catalog, statuses, orders)
                   : run_sweep(opts, scale, orders);
    }

    const std::vector<Fill> fills =
        queue ? run_queue_once(opts, scale, opts.entry_ns, catalog, statuses, orders,
                               opts.stats ? "" : nullptr)
              : run_once(opts, scale, opts.entry_ns, open_source(opts), orders, opts.stats);

    if (opts.naked_window) {
      return run_naked_window(opts, scale, fills);
    }
    if (!orders.empty()) {
      print_fills(fills, queue);
    }
  } catch (const BookreplayError& e) {
    std::fprintf(stderr, "replay_demo: %s\n", e.what());
    return 1;
  }
  return 0;
}
