// Replays a real MBO day through the queue engine over the reference book and
// over the fast one, and compares every fill, every counter and the shadow
// validation's report. book_oracle asks whether the books differ; this asks
// whether that could change a fill.

#include "bookreplay/fill_oracle.hpp"

#include "bookreplay/book.hpp"
#include "bookreplay/dbn.hpp"
#include "bookreplay/definition.hpp"
#include "bookreplay/fast_book.hpp"
#include "bookreplay/mbo_source.hpp"
#include "bookreplay/order.hpp"
#include "bookreplay/queue_replay.hpp"
#include "bookreplay/shadow_validation.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "books.hpp"
#include "cli.hpp"
#include "ghosts.hpp"
#include "reports.hpp"
#include "session.hpp"

namespace {

using namespace bookreplay;
using namespace bookreplay::tools;

constexpr std::size_t kContextDepth = 8;

/// Far enough to rest first, near enough that most are elected.
constexpr std::int64_t kStopDistanceTicks = 8;

struct Options {
  std::string mbo_path;
  std::string status_path;
  std::string definition_path;
  std::int64_t protection_ticks = -1;
  std::int64_t entry_ns = 0;
  GhostOptions program;
};

int usage() {
  std::fprintf(
      stderr,
      "usage: fill_oracle <mbo.dbn[.zst]> --status FILE.dbn[.zst] --definition FILE.dbn[.zst]\n"
      "                   --instrument N --protection-ticks N [--entry-ns N] [--seed N]\n"
      "                   %s\n"
      "\n"
      "--entry-ns is the latency of every order and cancel, 0 unless given.\n",
      kPeriodUsage);
  return 2;
}

struct Run {
  std::vector<Fill> fills;
  std::vector<std::pair<std::string, std::uint64_t>> stats;
  std::string shadow;
  std::uint64_t shadow_compared = 0;
};

/// The engine and the validation each need a book of their own.
template <typename B>
Run run_over(const InstrumentCatalog& catalog, const Day& day, std::span<const StatusMsg> statuses,
             std::span<const Ghost> ghosts, const QueueReplayConfig& config) {
  Run run;
  {
    B book;
    set_tick_sizes(book, catalog);
    QueueReplay<B> engine{book, std::make_unique<MboSpanSource>(day.records), statuses, config};
    run.fills = run_program(engine, ghosts);
    each_queue_stat(engine.stats(), [&run](const char* name, std::uint64_t value) {
      run.stats.emplace_back(name, value);
    });
  }

  B book;
  set_tick_sizes(book, catalog);
  typename ShadowValidation<B>::Options shadow_opts;
  shadow_opts.instrument_id = config.instrument_id;
  ShadowValidation<B> shadow{book, statuses, shadow_opts};
  for (const MboMsg& rec : day.records) {
    shadow.before(rec);
    book.apply(rec);
    shadow.after(rec);
  }
  shadow.finish();
  append_shadow_counts(run.shadow, shadow.report());
  append_shadow_tables(run.shadow, shadow.report());
  run.shadow_compared = shadow.report().score(ModifyRule::kBook).compared;
  return run;
}

/// The runs agreed on every record before this fill. Null past both ends.
const Fill* earlier_of(std::span<const Fill> reference, std::span<const Fill> fast,
                       std::size_t index) {
  const Fill* a = index < reference.size() ? &reference[index] : nullptr;
  const Fill* b = index < fast.size() ? &fast[index] : nullptr;
  if (a == nullptr || b == nullptr) {
    return a != nullptr ? a : b;
  }
  return b->ts_ns < a->ts_ns ? b : a;
}

void append_fill_row(std::string& out, const char* label, std::span<const Fill> fills,
                     std::size_t index) {
  if (index >= fills.size()) {
    return;
  }
  out += label;
  out += '\t';
  append_fill(out, fills[index], true);
  out += '\n';
}

int run(const Options& opts) {
  const Day day = read_day(opts.mbo_path);
  const InstrumentCatalog catalog = read_catalog(opts.definition_path, day.metadata);
  const std::uint32_t instrument_id = opts.program.instrument_id;
  const InstrumentDefinition& instrument = definition_of(catalog, instrument_id);
  require_fifo(instrument);
  const std::vector<StatusMsg> statuses = read_status(opts.status_path, day.metadata);
  const TickScale scale = instrument.tick_scale();

  GhostOptions program = opts.program;
  // An elected stop reads the book as its event closes, where every other order
  // reads it as one opens.
  program.stop_ticks = kStopDistanceTicks;
  Book scanned;
  const DayScan scan = scan_day(scanned, day, statuses, scale, program);

  QueueReplayConfig config{.latency = Latency{opts.entry_ns, opts.entry_ns, opts.entry_ns},
                           .scale = scale,
                           .protection = ProtectionBand{opts.protection_ticks},
                           .instrument_id = instrument_id};
  // To compare every way the engine fills.
  config.credit_crossings = true;
  config.reserve_live_orders = scan.ghosts.size();
  const Run reference = run_over<Book>(catalog, day, statuses, scan.ghosts, config);
  const Run fast = run_over<FastBook>(catalog, day, statuses, scan.ghosts, config);

  const std::optional<FillDifference> fill = first_fill_difference(reference.fills, fast.fills);
  std::string details;
  if (fill) {
    details += "difference\tfill";
    field(details, std::to_string(fill->index));
    field(details, fill->field);
    field(details, std::to_string(fill->reference));
    field(details, std::to_string(fill->candidate));
    details += '\n';
    details += "columns\t";
    details += fill_columns(true);
    details += '\n';
    append_fill_row(details, "reference", reference.fills, fill->index);
    append_fill_row(details, "fast", fast.fills, fill->index);
    if (const Fill* first = earlier_of(reference.fills, fast.fills, fill->index)) {
      if (const std::optional<std::size_t> at =
              record_of(day, instrument_id, first->ts_ns, first->sequence)) {
        for (std::size_t i = *at >= kContextDepth ? *at + 1 - kContextDepth : 0; i <= *at; ++i) {
          details += "context";
          field(details, std::to_string(i));
          append_mbo(details, day.records[i]);
          details += '\n';
        }
      }
    }
  }

  std::uint64_t counters = 0;
  for (std::size_t i = 0; i < reference.stats.size(); ++i) {
    if (reference.stats[i].second == fast.stats[i].second) {
      continue;
    }
    ++counters;
    details += "difference\tcounter";
    field(details, reference.stats[i].first);
    field(details, std::to_string(reference.stats[i].second));
    field(details, std::to_string(fast.stats[i].second));
    details += '\n';
  }

  const LineDifferences shadow = compare_lines(reference.shadow, fast.shadow);
  if (shadow.count != 0) {
    details += "difference\tshadow\treference\t" + shadow.first_reference + '\n';
    details += "difference\tshadow\tfast\t" + shadow.first_candidate + '\n';
  }

  const bool ok = !fill && counters == 0 && shadow.count == 0;
  std::string out;
  row(out, "records", day.records.size());
  row(out, "orders", scan.ghosts.size());
  row(out, "reference_fills", reference.fills.size());
  row(out, "fast_fills", fast.fills.size());
  for (const auto& [name, value] : reference.stats) {
    out += "engine_";
    row(out, name.c_str(), value);
  }
  row(out, "shadow_compared", reference.shadow_compared);
  row(out, "fills_differ", fill ? 1 : 0);
  row(out, "counters_differing", counters);
  row(out, "shadow_lines_differing", shadow.count);
  row(out, "ok", ok ? 1 : 0);
  out += details;
  std::fwrite(out.data(), 1, out.size(), stdout);

  if (reference.fills.empty()) {
    std::fputs("fill_oracle: no order was filled, so ok proves nothing about fills\n", stderr);
  }
  if (reference.shadow_compared == 0) {
    std::fputs(
        "fill_oracle: no print reached a followed order, so ok proves nothing about the "
        "shadow validation\n",
        stderr);
  }
  return ok ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    return usage();
  }

  Options opts;
  opts.mbo_path = argv[1];
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    const bool has_value = i + 1 < argc;
    if (arg == "--status" && has_value) {
      opts.status_path = argv[++i];
    } else if (arg == "--definition" && has_value) {
      opts.definition_path = argv[++i];
    } else if (arg == "--instrument" && has_value) {
      if (!parse_u32(argv[++i], opts.program.instrument_id)) {
        return usage();
      }
    } else if (arg == "--protection-ticks" && has_value) {
      if (!parse_i64(argv[++i], opts.protection_ticks) || opts.protection_ticks < 0) {
        return usage();
      }
    } else if (arg == "--entry-ns" && has_value) {
      if (!parse_i64(argv[++i], opts.entry_ns) || opts.entry_ns < 0) {
        return usage();
      }
    } else if (arg == "--seed" && has_value) {
      if (!parse_u64(argv[++i], opts.program.seed)) {
        return usage();
      }
    } else if (has_value && read_period("fill_oracle", arg, argv[i + 1], opts.program)) {
      ++i;
    } else {
      return usage();
    }
  }

  if (opts.status_path.empty() || opts.definition_path.empty() || opts.program.instrument_id == 0 ||
      opts.protection_ticks < 0) {
    std::fputs(
        "fill_oracle: --status, --definition, --instrument and --protection-ticks are all "
        "required\n",
        stderr);
    return usage();
  }

  try {
    return run(opts);
  } catch (const BookreplayError& e) {
    std::fprintf(stderr, "fill_oracle: %s\n", e.what());
    return 1;
  }
}
