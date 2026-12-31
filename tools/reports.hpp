// The queue engine's fills and counters and the shadow validation's report,
// written once so that the tool that prints them and the tool that compares
// them between two books cannot disagree about what there is to see.

#ifndef BOOKREPLAY_TOOLS_REPORTS_HPP
#define BOOKREPLAY_TOOLS_REPORTS_HPP

#include "bookreplay/dbn.hpp"
#include "bookreplay/order.hpp"
#include "bookreplay/queue_positions.hpp"
#include "bookreplay/queue_replay.hpp"
#include "bookreplay/shadow_validation.hpp"

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>

#include "cli.hpp"

namespace bookreplay::tools {

/// Lines are paired by place, and a missing one reads as empty.
struct LineDifferences {
  std::uint64_t count = 0;
  std::string first_reference;
  std::string first_candidate;
};

inline LineDifferences compare_lines(const std::string& reference, const std::string& candidate) {
  LineDifferences out;
  std::istringstream in_reference{reference};
  std::istringstream in_candidate{candidate};
  while (true) {
    std::string a;
    std::string b;
    const bool has_a = static_cast<bool>(std::getline(in_reference, a));
    const bool has_b = static_cast<bool>(std::getline(in_candidate, b));
    if (!has_a && !has_b) {
      return out;
    }
    if (has_a == has_b && a == b) {
      continue;
    }
    if (out.count++ == 0) {
      out.first_reference = a;
      out.first_candidate = b;
    }
  }
}

/// Every counter of the accounting, as visit(name, value).
template <typename Visit>
void each_queue_counter(const QueueCounters& c, Visit&& visit) {
  visit("aggressor_fills", c.aggressor_fills);
  visit("fills_on_unknown_orders", c.fills_on_unknown_orders);
  visit("fills_off_resting_price", c.fills_off_resting_price);
  visit("fills_without_a_side", c.fills_without_a_side);
  visit("fills_before_a_print", c.fills_before_a_print);
  visit("hidden_lots", c.hidden_lots);
  visit("prints_on_both_sides", c.prints_on_both_sides);
  visit("prints_without_fills", c.prints_without_fills);
  visit("unattributed_lots", c.unattributed_lots);
  visit("no_aggressor_reaches", c.no_aggressor_reaches);
  visit("unchanged_modifies", c.unchanged_modifies);
}

/// Every counter of the queue engine, as visit(name, value).
template <typename Visit>
void each_queue_stat(const QueueReplayStats& q, Visit&& visit) {
  visit("records", q.records);
  visit("events", q.events);
  visit("prints", q.prints);
  visit("unusable_prints", q.unusable_prints);
  visit("unfinished_events", q.unfinished_events);
  visit("arrivals", q.arrivals);
  visit("fills", q.fills);
  visit("partial_fills", q.partial_fills);
  visit("queue_fills", q.queue_fills);
  visit("through_fills", q.through_fills);
  visit("remainder_fills", q.remainder_fills);
  visit("cross_fills", q.cross_fills);
  visit("walk_fills", q.walk_fills);
  visit("walked_qty", q.walked_qty);
  visit("elections", q.elections);
  visit("stop_entry_rejects", q.stop_entry_rejects);
  visit("market_rejects", q.market_rejects);
  visit("session_rejects", q.session_rejects);
  visit("session_voids", q.session_voids);
  visit("clear_voids", q.clear_voids);
  visit("oco_reductions", q.oco_reductions);
  visit("oco_cancels", q.oco_cancels);
  visit("cancels_applied", q.cancels_applied);
  visit("late_arm_orders", q.late_arm_orders);
  visit("late_arm_ns_total", q.late_arm_ns_total);
  visit("through_with_visible_ahead", q.through_with_visible_ahead);
  each_queue_counter(q, visit);
  visit("reallocations", q.reallocations);
}

/// One fill, without the newline. `with_walk_level` adds the level of depth
/// an aggressive fill came from, which only an engine that keeps a book has.
inline void append_fill(std::string& out, const Fill& f, bool with_walk_level) {
  out += std::to_string(f.seq);
  field(out, std::to_string(f.order_id));
  field(out, std::to_string(f.oco_group));
  field(out, std::to_string(f.ts_ns));
  field(out, std::to_string(f.ts_event));
  field(out, std::to_string(f.price));
  field(out, std::to_string(f.price_ticks));
  field(out, std::to_string(f.qty));
  field(out, std::to_string(f.remaining));
  field(out, std::to_string(f.print_size));
  field(out, std::to_string(f.sequence));
  field(out, side_name(f.side));
  field(out, side_name(f.aggressor));
  field(out, fill_reason_name(f.reason));
  if (with_walk_level) {
    field(out, std::to_string(f.walk_level));
  }
}

inline std::string fill_columns(bool with_walk_level) {
  std::string out =
      "seq\torder_id\toco\tts_ns\tts_event\tprice\tprice_ticks\tqty\tremaining\t"
      "print_size\tsequence\tside\taggressor\treason";
  if (with_walk_level) {
    out += "\twalk_level";
  }
  return out;
}

inline void append_shadow_counts(std::string& out, const ShadowReport& report) {
  row(out, "records", report.records);
  row(out, "events", report.events);
  row(out, "unfinished_events", report.unfinished_events);
  row(out, "prints", report.prints);
  row(out, "orders", report.orders);
  row(out, "excluded_snapshot", report.excluded_snapshot);
  row(out, "excluded_outside_trading", report.excluded_outside_trading);
  row(out, "excluded_never_rested", report.excluded_never_rested);
  row(out, "twins", report.twins);
  row(out, "twins_exact", report.twins_exact);
  row(out, "twins_withdrawn", report.twins_withdrawn);
  row(out, "twins_early", report.twins_early);
  row(out, "twins_late", report.twins_late);
  row(out, "twins_untested", report.twins_untested);
  row(out, "twins_cut_short", report.twins_cut_short);
  row(out, "order_fills", report.order_fills);
  row(out, "order_lots", report.order_lots);
  row(out, "order_hidden_lots", report.order_hidden_lots);
  row(out, "order_aggressor_fills", report.order_aggressor_fills);
  row(out, "aggressor_events", report.aggressor_events);
  row(out, "fills_without_a_twin", report.fills_without_a_twin);
  row(out, "modified_twins", report.modified_twins);
  row(out, "rule_tests", report.rule_tests);
  row(out, "twins_rule_tested", report.twins_rule_tested);
  for (std::size_t i = 0; i < kShadowCauses; ++i) {
    out += "cause_";
    out += shadow_cause_name(static_cast<ShadowCause>(i));
    field(out, std::to_string(report.causes[i]));
    out += '\n';
  }
  each_queue_counter(report.counters, [&out](const char* name, std::uint64_t value) {
    out += "accounting_";
    row(out, name, value);
  });
  row(out, "digest", report.digest);
  row(out, "reconciles", report.reconciles() ? 1 : 0);
}

/// The modify rules side by side, then the disagreements kept and the records
/// that led up to the first one nothing explains.
inline void append_shadow_tables(std::string& out, const ShadowReport& report) {
  out +=
      "rule\tname\tcompared\tagreed\twithdrawn\tearly\tlate\tearly_lots\tlate_lots\t"
      "rule_tests_held\tdiffers_from_book\tbook_held_there\titself_held_there\n";
  for (std::size_t i = 0; i < kModifyRules; ++i) {
    const auto rule = static_cast<ModifyRule>(i);
    const ShadowScore& score = report.score(rule);
    out += "rule";
    field(out, modify_rule_name(rule));
    field(out, std::to_string(score.compared));
    field(out, std::to_string(score.agreed));
    field(out, std::to_string(score.withdrawn));
    field(out, std::to_string(score.early));
    field(out, std::to_string(score.late));
    field(out, std::to_string(score.early_lots));
    field(out, std::to_string(score.late_lots));
    field(out, std::to_string(report.rule_tests_held[i]));
    field(out, std::to_string(report.rule_differs[i]));
    field(out, std::to_string(report.book_held_where_differs[i]));
    field(out, std::to_string(report.rule_held_where_differs[i]));
    out += '\n';
  }

  for (const ShadowDisagreement& d : report.disagreements) {
    out += "disagreement";
    field(out, std::to_string(d.record_index));
    field(out, shadow_cause_name(d.cause));
    field(out, std::to_string(d.order_id));
    field(out, std::string{static_cast<char>(d.side)});
    field(out, value_text(d.price));
    field(out, std::to_string(d.predicted));
    field(out, std::to_string(d.filled));
    out += '\n';
  }

  // The ring holds records of every instrument, so the indices are those of
  // the last records read before the event closed, not of the event alone.
  const std::size_t depth = report.first_unexplained_context.size();
  const std::uint64_t last = report.first_unexplained_record;
  for (std::size_t i = 0; i < depth; ++i) {
    out += "context";
    field(out, std::to_string(last - (depth - 1 - i)));
    append_mbo(out, report.first_unexplained_context[i]);
    out += '\n';
  }
}

}  // namespace bookreplay::tools

#endif  // BOOKREPLAY_TOOLS_REPORTS_HPP
