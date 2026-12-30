// Replays a real MBO day and holds the queue accounting to the venue: every
// order added in continuous trading is followed by a twin that never sees the
// order's own fills, and what the accounting says reached the twin in each
// event is compared with what the venue filled on the order in it.

#include "bookreplay/dbn.hpp"
#include "bookreplay/definition.hpp"
#include "bookreplay/mbo_source.hpp"
#include "bookreplay/queue_replay.hpp"
#include "bookreplay/shadow_validation.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "books.hpp"
#include "cli.hpp"
#include "reports.hpp"
#include "session.hpp"

namespace {

using namespace bookreplay;
using namespace bookreplay::tools;

struct Options {
  std::string mbo_path;
  std::string status_path;
  std::string definition_path;
  std::uint32_t instrument_id = 0;
  std::uint64_t limit = 0;
  BookChoice book = BookChoice::kReference;
};

int usage() {
  std::fputs(
      "usage: fill_shadow <mbo.dbn[.zst]> --status FILE.dbn[.zst] --definition FILE.dbn[.zst]\n"
      "                   --instrument N [--book reference|fast] [--limit N]\n",
      stderr);
  return 2;
}

void print_report(const ShadowReport& report, bool truncated, bool ok) {
  std::string out;
  append_shadow_counts(out, report);
  row(out, "truncated", truncated ? 1 : 0);
  row(out, "ok", ok ? 1 : 0);
  append_shadow_tables(out, report);
  std::fwrite(out.data(), 1, out.size(), stdout);
}

template <typename B>
int replay(B& book, MboSource& source, const Options& opts, std::span<const StatusMsg> statuses) {
  typename ShadowValidation<B>::Options shadow_opts;
  shadow_opts.instrument_id = opts.instrument_id;
  ShadowValidation<B> shadow{book, statuses, shadow_opts};

  bool truncated = false;
  std::uint64_t read = 0;
  while (const MboMsg* rec = source.next()) {
    shadow.before(*rec);
    book.apply(*rec);
    shadow.after(*rec);
    if (opts.limit != 0 && ++read >= opts.limit) {
      truncated = true;
      break;
    }
  }
  shadow.finish();

  const ShadowReport& report = shadow.report();
  const bool ok = report.ok() && report.reconciles();
  print_report(report, truncated, ok);
  if (shadow.status_records() == 0) {
    std::fputs(
        "fill_shadow: the status file never describes this instrument, so no order was "
        "followed and ok proves nothing\n",
        stderr);
  } else if (report.score(ModifyRule::kBook).compared == 0) {
    std::fputs("fill_shadow: no print reached a followed order, so ok proves nothing\n", stderr);
  }
  if (truncated) {
    std::fputs("fill_shadow: the run stopped at --limit, so ok covers only the records read\n",
               stderr);
  }
  return ok ? 0 : 1;
}

int run(const Options& opts) {
  DbnMboSource source{std::filesystem::path{opts.mbo_path}};
  const InstrumentCatalog catalog = read_catalog(opts.definition_path, source.metadata());
  require_fifo(definition_of(catalog, opts.instrument_id));
  const std::vector<StatusMsg> statuses = read_status(opts.status_path, source.metadata());
  return with_book(opts.book, catalog,
                   [&](auto& book) { return replay(book, source, opts, statuses); });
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
      if (!parse_u32(argv[++i], opts.instrument_id)) {
        return usage();
      }
    } else if (arg == "--limit" && has_value) {
      if (!parse_u64(argv[++i], opts.limit)) {
        return usage();
      }
    } else if (arg == "--book" && has_value) {
      if (!parse_book(argv[++i], opts.book)) {
        return usage();
      }
    } else {
      return usage();
    }
  }

  if (opts.status_path.empty() || opts.definition_path.empty() || opts.instrument_id == 0) {
    std::fputs("fill_shadow: --status, --definition and --instrument are all required\n", stderr);
    return usage();
  }

  try {
    return run(opts);
  } catch (const BookreplayError& e) {
    std::fprintf(stderr, "fill_shadow: %s\n", e.what());
    return 1;
  }
}
