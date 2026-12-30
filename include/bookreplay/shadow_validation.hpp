// Checks the queue accounting, and the book's queue order underneath it,
// against what the venue did.
//
// Every real order added in continuous trading gets a twin: a position at the
// order's own place in its queue, blind to the order itself. What the
// accounting brings the twin in an event predicts what the venue filled on the
// order in it, and the order's own F records are the truth.
//
// A disagreement gets its cause from the stream and the book alone. Taken from
// the accounting, a faulty one could explain its own mistakes.
//
// The comparison is lopsided. The print that reaches a twin includes its
// order's own fill, so counting too much as ahead shows only where the venue
// withdrew an order that printed quantity had passed. How much a print at a
// worse price brings is not tested at all: the venue gets there only once it is
// done with the better one.

#ifndef BOOKREPLAY_SHADOW_VALIDATION_HPP
#define BOOKREPLAY_SHADOW_VALIDATION_HPP

#include "bookreplay/book.hpp"
#include "bookreplay/book_view.hpp"
#include "bookreplay/context_ring.hpp"
#include "bookreplay/dbn.hpp"
#include "bookreplay/order.hpp"
#include "bookreplay/queue_positions.hpp"
#include "bookreplay/replay_invariants.hpp"
#include "bookreplay/session_gate.hpp"

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace bookreplay {

template <typename B>
concept ShadowBook = requires(const B& book, std::uint32_t instrument_id, std::uint64_t order_id) {
  { book.last_stamp() } -> std::convertible_to<std::uint64_t>;
  {
    resting_view(book, instrument_id, order_id)
  } -> std::convertible_to<std::optional<RestingView>>;
};

/// What an M at an unchanged price does to an order's place in its queue. A
/// twin keeps a place under each, and only the events where they predict
/// differently test the book's rule.
enum class ModifyRule : std::uint8_t {
  kBook,  ///< what `keeps_priority` says
  kNeverRequeue,
  kAlwaysRequeue,
};

inline constexpr std::size_t kModifyRules =
    static_cast<std::size_t>(ModifyRule::kAlwaysRequeue) + 1;

[[nodiscard]] const char* modify_rule_name(ModifyRule rule) noexcept;

/// Why the accounting and the venue disagreed about one order in one event.
enum class ShadowCause : std::uint8_t {
  /// The venue withdrew the order where no print of the event had reached. It
  /// does that only to an order the aggressor has got to, so the aggressor had
  /// more to give than its prints show, and the feed does not carry the rest.
  kWithdrawnUnreached,
  /// Two icebergs at one price were refreshed in one event. The venue queued
  /// them in the order their tranches ran out; the stream publishes their M's
  /// in another, and the book follows the stream.
  kRefreshOrder,
  /// A fill went through the order's price and left it resting.
  kPriorityBreach,
  /// A fill at the order's price on an order the book does not hold, or in a
  /// print whose fills rested on both sides.
  kUnplacedFill,
  /// A print at the order's price was larger than its fills.
  kUnattributed,
  kUnexplained,
};

inline constexpr std::size_t kShadowCauses =
    static_cast<std::size_t>(ShadowCause::kUnexplained) + 1;

[[nodiscard]] const char* shadow_cause_name(ShadowCause cause) noexcept;

struct ShadowScore {
  /// Twin-events: an order whose price a print reached or went through, or
  /// that the venue filled, in one event.
  std::uint64_t compared = 0;
  std::uint64_t agreed = 0;
  /// The venue cancelled the order inside an event whose prints the accounting
  /// brought to it. That is self-match prevention, which takes out only an
  /// order the aggressor has got to, so it confirms the prediction.
  std::uint64_t withdrawn = 0;
  /// Brought more than the venue filled on an order it left resting.
  std::uint64_t early = 0;
  /// Brought less than the venue filled, or nothing more to one it withdrew.
  std::uint64_t late = 0;
  std::uint64_t early_lots = 0;
  std::uint64_t late_lots = 0;
};

struct ShadowDisagreement {
  /// The record that closed the event.
  std::uint64_t record_index = 0;
  std::uint64_t order_id = 0;
  Side side = Side::kNone;
  std::int64_t price = 0;
  std::uint64_t predicted = 0;
  std::uint64_t filled = 0;
  ShadowCause cause = ShadowCause::kUnexplained;
};

struct ShadowReport {
  std::uint64_t records = 0;
  /// The instrument's events in continuous trading.
  std::uint64_t events = 0;
  std::uint64_t unfinished_events = 0;  ///< the data broke off inside them
  std::uint64_t prints = 0;

  std::uint64_t orders = 0;
  /// Restated by a snapshot: when they joined their queues is not in the file.
  std::uint64_t excluded_snapshot = 0;
  std::uint64_t excluded_outside_trading = 0;
  /// Added and gone inside one event.
  std::uint64_t excluded_never_rested = 0;
  std::uint64_t twins = 0;

  // A twin by the first event that was not an exact agreement under the
  // book's rule, or by having had none.
  std::uint64_t twins_exact = 0;
  std::uint64_t twins_withdrawn = 0;
  std::uint64_t twins_early = 0;
  std::uint64_t twins_late = 0;
  /// No print ever reached its price.
  std::uint64_t twins_untested = 0;
  /// Trading stopped, or the book was cleared.
  std::uint64_t twins_cut_short = 0;

  /// On followed orders. Hidden lots are those beyond what the order showed.
  std::uint64_t order_fills = 0;
  std::uint64_t order_lots = 0;
  std::uint64_t order_hidden_lots = 0;
  /// F's naming a followed order as its own print's aggressor, and the
  /// twin-events left out for it.
  std::uint64_t order_aggressor_fills = 0;
  std::uint64_t aggressor_events = 0;
  std::uint64_t fills_without_a_twin = 0;

  std::array<ShadowScore, kModifyRules> rules{};
  std::uint64_t modified_twins = 0;
  /// Twin-events where the three rules do not all predict alike, and how many
  /// of those each rule got right.
  std::uint64_t rule_tests = 0;
  std::array<std::uint64_t, kModifyRules> rule_tests_held{};
  std::uint64_t twins_rule_tested = 0;
  /// Twin-events where each rule predicts other than the book's does, and how
  /// many of those the book's rule and the rule itself got right.
  std::array<std::uint64_t, kModifyRules> rule_differs{};
  std::array<std::uint64_t, kModifyRules> book_held_where_differs{};
  std::array<std::uint64_t, kModifyRules> rule_held_where_differs{};

  /// The book rule's disagreements by cause; they sum to its early and late.
  std::array<std::uint64_t, kShadowCauses> causes{};
  std::vector<ShadowDisagreement> disagreements;  ///< capped, unlike the counts
  /// Ends with the record that closed the event, `first_unexplained_record`.
  std::vector<MboMsg> first_unexplained_context;
  std::uint64_t first_unexplained_record = 0;

  QueueCounters counters{};
  /// Over every prediction, so that two runs compare in one number.
  std::uint64_t digest = kFnvOffset;
  bool finished = false;

  [[nodiscard]] std::uint64_t count(ShadowCause cause) const noexcept {
    return causes[static_cast<std::size_t>(cause)];
  }

  [[nodiscard]] const ShadowScore& score(ModifyRule rule) const noexcept {
    return rules[static_cast<std::size_t>(rule)];
  }

  [[nodiscard]] bool reconciles() const noexcept {
    const ShadowScore& book = score(ModifyRule::kBook);
    std::uint64_t caused = 0;
    for (const std::uint64_t n : causes) {
      caused += n;
    }
    bool scores = true;
    for (const ShadowScore& s : rules) {
      scores = scores && s.compared == s.agreed + s.withdrawn + s.early + s.late;
    }
    return scores && caused == book.early + book.late &&
           orders == twins + excluded_snapshot + excluded_outside_trading + excluded_never_rested &&
           (!finished ||
            twins == twins_exact + twins_withdrawn + twins_early + twins_late + twins_untested);
  }

  [[nodiscard]] bool ok() const noexcept { return count(ShadowCause::kUnexplained) == 0; }
};

/// Call before(), apply the record to the book, then after(); finish() when
/// the stream ends. Follows one instrument. Non-owning.
///
/// `Kernel` is the accounting under test, a parameter so that tests can plant
/// a fault in it.
template <ShadowBook B, typename Kernel = QueuePositions>
class ShadowValidation {
 public:
  static constexpr std::size_t kContextDepth = 8;

  struct Options {
    std::uint32_t instrument_id = 0;
    /// The instrument's state before its first status record.
    bool trading_at_start = false;
    /// Of each kind, so that explained ones cannot crowd out an unexplained one.
    std::size_t max_disagreements = 16;
  };

  ShadowValidation(const B& book, std::span<const StatusMsg> statuses, Options opts)
      : book_(&book),
        opts_(opts),
        gate_(statuses, opts.instrument_id, opts.trading_at_start),
        kernel_(report_.counters) {}

  ShadowValidation(const ShadowValidation&) = delete;
  ShadowValidation& operator=(const ShadowValidation&) = delete;

  void before(const MboMsg& rec) {
    context_.push(rec);
    if (rec.hd.instrument_id != opts_.instrument_id || has_flag(rec, kFlagSnapshot)) {
      return;
    }
    if (!event_open_) {
      open_event(rec);
    }
    if (!continuous_) {
      return;
    }
    switch (action_of(rec)) {
      case Action::kTrade:
        ++report_.prints;
        printed_ = true;
        aggressor_ = rec.order_id;
        evidence_.open_print(rec);
        kernel_.on_trade(rec);
        break;
      case Action::kFill:
        note_fill(rec);
        kernel_.on_fill(rec, [this, &rec] { return resting(rec.order_id); });
        break;
      case Action::kModify:
        kernel_.on_modify(rec, [this, &rec] { return resting(rec.order_id); });
        note_modify(rec);
        break;
      case Action::kAdd:
      case Action::kCancel:
      case Action::kClear:
      case Action::kNone:
        break;
    }
  }

  void after(const MboMsg& rec) {
    ++report_.records;
    if (rec.hd.instrument_id != opts_.instrument_id) {
      return;
    }
    const Action action = action_of(rec);
    if (action == Action::kClear) {
      cut_short();
      // The gap this snapshot closes took the event's last record.
      if (has_flag(rec, kFlagSnapshot) && event_open_) {
        abandon_event();
      }
    }
    const bool adds = action == Action::kAdd && placeable(side_of(rec), rec.order_id);
    if (has_flag(rec, kFlagSnapshot)) {
      if (adds) {
        ++report_.orders;
        ++report_.excluded_snapshot;
      }
      return;
    }
    if (adds) {
      added_.push_back(rec.order_id);
    }
    if (action == Action::kAdd || action == Action::kModify || action == Action::kCancel) {
      touched_.push_back(rec.order_id);
    }
    if (action == Action::kModify || (action == Action::kCancel && printed_)) {
      if (const auto found = by_id_.find(rec.order_id); found != by_id_.end()) {
        if (action == Action::kModify) {
          // The back of the queue as of this M.
          twins_[found->second].back_stamp = book_->last_stamp();
        } else {
          // Compared even if nothing filled it: the venue may have withdrawn it.
          see(found->second);
        }
      }
    }
    if (is_event_boundary(rec)) {
      close_event();
    }
  }

  void finish() {
    for (std::uint32_t index = 0; index < twins_.size(); ++index) {
      if (twins_[index].live) {
        retire(index);
      }
    }
    report_.finished = true;
  }

  [[nodiscard]] const ShadowReport& report() const noexcept { return report_; }

  [[nodiscard]] bool ok() const noexcept { return report_.ok(); }

  [[nodiscard]] std::size_t status_records() const noexcept { return gate_.records(); }

 private:
  static constexpr std::uint32_t kNoTwin = std::numeric_limits<std::uint32_t>::max();
  static constexpr std::uint64_t kEverything = std::numeric_limits<std::uint64_t>::max();
  static constexpr std::size_t kBookRule = static_cast<std::size_t>(ModifyRule::kBook);
  static constexpr std::size_t kNeverRule = static_cast<std::size_t>(ModifyRule::kNeverRequeue);
  static constexpr std::size_t kAlwaysRule = static_cast<std::size_t>(ModifyRule::kAlwaysRequeue);

  enum class Outcome : std::uint8_t { kUntested, kExact, kWithdrawn, kEarly, kLate };

  struct Twin {
    std::uint64_t order_id = 0;
    Side side = Side::kNone;
    std::int64_t price = 0;
    /// As the open event began.
    std::uint32_t shown = 0;
    /// Per modify rule. Rules that agree on the stamp share a slot.
    std::array<QueuePositions::Slot, kModifyRules> slot{};
    std::array<std::uint64_t, kModifyRules> stamp{};
    std::uint64_t back_stamp = 0;
    /// The event that refreshed this order alongside another at its price, or 0.
    std::uint64_t refreshed_with = 0;

    // The open event.
    std::array<std::uint64_t, kModifyRules> reached{};
    std::uint64_t filled = 0;
    bool seen = false;
    bool was_filled = false;
    bool aggressed = false;
    bool modified = false;
    bool moved = false;

    Outcome outcome = Outcome::kUntested;
    bool ever_modified = false;
    bool rule_tested = false;
    bool live = false;
    std::uint32_t next_free = kNoTwin;
  };

  /// Where one event's fills went, from the stream and the book alone.
  class Evidence {
   public:
    struct Level {
      Side side = Side::kNone;
      std::int64_t price = 0;
      /// The furthest back a displayed lot was filled.
      std::uint64_t deepest_stamp = 0;
      /// A hidden lot was filled, or an order that came to this price inside the
      /// event. Both rank behind everything that was resting here.
      bool passed_everything = false;
      bool unplaced = false;
      bool unattributed = false;
    };

    void clear() noexcept {
      levels_.clear();
      lowest_bid_fill_ = std::numeric_limits<std::int64_t>::max();
      highest_ask_fill_ = std::numeric_limits<std::int64_t>::min();
      print_open_ = false;
    }

    void open_print(const MboMsg& trade) {
      close_print();
      print_open_ = true;
      print_price_ = trade.price;
      print_size_ = trade.size;
      print_filled_ = 0;
      print_side_ = Side::kNone;
    }

    /// Not for the aggressor's own fills. `held` is the order the fill names.
    void fill(const MboMsg& rec, const std::optional<RestingView>& held) {
      print_filled_ += rec.size;
      Side side = side_of(rec);
      if (side != Side::kBid && side != Side::kAsk) {
        if (!held) {
          level_for(Side::kBid, rec.price).unplaced = true;
          level_for(Side::kAsk, rec.price).unplaced = true;
          return;
        }
        side = held->side;
      }
      if (print_open_ && print_side_ != Side::kNone && print_side_ != side) {
        level_for(Side::kBid, print_price_).unplaced = true;
        level_for(Side::kAsk, print_price_).unplaced = true;
      }
      print_side_ = side;
      if (side == Side::kBid) {
        lowest_bid_fill_ = std::min(lowest_bid_fill_, rec.price);
      } else {
        highest_ask_fill_ = std::max(highest_ask_fill_, rec.price);
      }
      Level& level = level_for(side, rec.price);
      if (!held) {
        level.unplaced = true;
        return;
      }
      if (held->side != side || held->price != rec.price) {
        level.passed_everything = true;
        return;
      }
      const std::uint64_t showing = held->size > held->filled ? held->size - held->filled : 0;
      if (showing != 0) {
        level.deepest_stamp = std::max(level.deepest_stamp, held->stamp);
      }
      if (rec.size > showing) {
        level.passed_everything = true;
      }
    }

    void close_print() {
      if (print_open_ && print_filled_ < print_size_) {
        level_for(Side::kBid, print_price_).unattributed = true;
        level_for(Side::kAsk, print_price_).unattributed = true;
      }
      print_open_ = false;
    }

    [[nodiscard]] const Level* find(Side side, std::int64_t price) const noexcept {
      for (const Level& level : levels_) {
        if (level.side == side && level.price == price) {
          return &level;
        }
      }
      return nullptr;
    }

    [[nodiscard]] bool traded_through(Side side, std::int64_t price) const noexcept {
      return side == Side::kBid ? lowest_bid_fill_ < price : highest_ask_fill_ > price;
    }

    /// Whether a fill at this price went to something queued behind `stamp`.
    [[nodiscard]] bool passed(Side side, std::int64_t price, std::uint64_t stamp) const noexcept {
      const Level* level = find(side, price);
      return level != nullptr && (level->passed_everything || level->deepest_stamp > stamp);
    }

   private:
    [[nodiscard]] Level& level_for(Side side, std::int64_t price) {
      for (Level& level : levels_) {
        if (level.side == side && level.price == price) {
          return level;
        }
      }
      levels_.push_back(Level{.side = side, .price = price});
      return levels_.back();
    }

    std::vector<Level> levels_;
    std::int64_t lowest_bid_fill_ = std::numeric_limits<std::int64_t>::max();
    std::int64_t highest_ask_fill_ = std::numeric_limits<std::int64_t>::min();
    bool print_open_ = false;
    std::int64_t print_price_ = 0;
    std::uint64_t print_size_ = 0;
    std::uint64_t print_filled_ = 0;
    Side print_side_ = Side::kNone;
  };

  [[nodiscard]] std::optional<RestingView> resting(std::uint64_t order_id) const {
    return resting_view(*book_, opts_.instrument_id, order_id);
  }

  void open_event(const MboMsg& first) {
    event_open_ = true;
    venue_now_ = std::max(venue_now_, static_cast<std::int64_t>(first.hd.ts_event));
    while (const std::optional<SessionGate::Change> change = gate_.take_change_before(venue_now_)) {
      if (!change->trading) {
        cut_short();
      }
    }
    continuous_ = gate_.continuous_at(venue_now_);
    if (continuous_) {
      ++report_.events;
      ++event_;
    }
    aggressor_ = 0;
    printed_ = false;
    evidence_.clear();
  }

  void abandon_event() {
    event_open_ = false;
    ++report_.unfinished_events;
    touched_.clear();
    added_.clear();
  }

  void see(std::uint32_t index) {
    Twin& twin = twins_[index];
    if (!twin.seen) {
      twin.seen = true;
      seen_.push_back(index);
    }
  }

  void note_fill(const MboMsg& rec) {
    const bool own = rec.order_id != 0 && rec.order_id == aggressor_;
    const std::optional<RestingView> held = resting(rec.order_id);
    if (!own) {
      evidence_.fill(rec, held);
    }
    const auto found = by_id_.find(rec.order_id);
    if (found == by_id_.end()) {
      if (!own) {
        ++report_.fills_without_a_twin;
      }
      return;
    }
    Twin& twin = twins_[found->second];
    see(found->second);
    if (own) {
      ++report_.order_aggressor_fills;
      twin.aggressed = true;
      return;
    }
    // Split as the accounting splits it: past what shows is a later tranche's.
    const std::uint64_t showing = held && held->size > held->filled ? held->size - held->filled : 0;
    const std::uint64_t visible = std::min<std::uint64_t>(rec.size, showing);
    twin.filled += visible;
    twin.was_filled = true;
    ++report_.order_fills;
    report_.order_lots += visible;
    report_.order_hidden_lots += rec.size - visible;
  }

  void note_modify(const MboMsg& rec) {
    const auto found = by_id_.find(rec.order_id);
    if (found == by_id_.end()) {
      return;
    }
    Twin& twin = twins_[found->second];
    twin.modified = true;
    const std::optional<RestingView> held = resting(rec.order_id);
    if (held && (held->price != rec.price || held->side != side_of(rec))) {
      twin.moved = true;
    }
  }

  void close_event() {
    event_open_ = false;
    if (continuous_) {
      evidence_.close_print();
      kernel_.close_event([this](const QueuePositions::Reach& reach, const MboMsg&) {
        const auto index = static_cast<std::uint32_t>(reach.tag);
        Twin& twin = twins_[index];
        see(index);
        for (std::size_t rule = 0; rule < kModifyRules; ++rule) {
          if (twin.slot[rule] == reach.slot) {
            const std::uint64_t so_far = twin.reached[rule];
            twin.reached[rule] =
                reach.quantity > kEverything - so_far ? kEverything : so_far + reach.quantity;
          }
        }
      });
      for (const std::uint32_t index : seen_) {
        compare(index);
      }
    }
    reconcile();
    // An index that reconcile() retired and reused is already clear.
    for (const std::uint32_t index : seen_) {
      Twin& twin = twins_[index];
      twin.seen = false;
      twin.was_filled = false;
      twin.aggressed = false;
      twin.reached = {};
      twin.filled = 0;
    }
    seen_.clear();
  }

  void compare(std::uint32_t index) {
    Twin& twin = twins_[index];
    if (twin.aggressed) {
      // It was not resting when it filled, and the M that moved it is still to come.
      ++report_.aggressor_events;
      return;
    }
    std::array<std::uint64_t, kModifyRules> predicted{};
    for (std::size_t rule = 0; rule < kModifyRules; ++rule) {
      predicted[rule] = std::min<std::uint64_t>(twin.shown, twin.reached[rule]);
    }
    const bool tests_rule = predicted[kBookRule] != predicted[kNeverRule] ||
                            predicted[kBookRule] != predicted[kAlwaysRule];
    if (tests_rule) {
      ++report_.rule_tests;
      if (!twin.rule_tested) {
        twin.rule_tested = true;
        ++report_.twins_rule_tested;
      }
    }
    const bool withdrawn = twin.filled < twin.shown && !resting(twin.order_id);
    fnv_mix(report_.digest, twin.order_id);
    fnv_mix(report_.digest, event_);
    fnv_mix(report_.digest, twin.filled);
    Outcome by_the_book = Outcome::kExact;
    for (std::size_t rule = 0; rule < kModifyRules; ++rule) {
      fnv_mix(report_.digest, predicted[rule]);
      ShadowScore& score = report_.rules[rule];
      ++score.compared;
      Outcome outcome = Outcome::kExact;
      if (withdrawn) {
        outcome = predicted[rule] > twin.filled ? Outcome::kWithdrawn : Outcome::kLate;
      } else if (predicted[rule] != twin.filled) {
        outcome = predicted[rule] > twin.filled ? Outcome::kEarly : Outcome::kLate;
      }
      const bool held = outcome == Outcome::kExact || outcome == Outcome::kWithdrawn;
      if (predicted[rule] != predicted[kBookRule]) {
        ++report_.rule_differs[rule];
        if (by_the_book == Outcome::kExact || by_the_book == Outcome::kWithdrawn) {
          ++report_.book_held_where_differs[rule];
        }
        if (held) {
          ++report_.rule_held_where_differs[rule];
        }
      }
      switch (outcome) {
        case Outcome::kUntested:
        case Outcome::kExact:
          ++score.agreed;
          break;
        case Outcome::kWithdrawn:
          ++score.withdrawn;
          break;
        case Outcome::kEarly:
          ++score.early;
          score.early_lots += predicted[rule] - twin.filled;
          break;
        case Outcome::kLate:
          ++score.late;
          score.late_lots += twin.filled > predicted[rule] ? twin.filled - predicted[rule] : 0;
          break;
      }
      if (tests_rule && held) {
        ++report_.rule_tests_held[rule];
      }
      if (rule == kBookRule) {
        by_the_book = outcome;
      }
    }

    if (twin.outcome == Outcome::kUntested || twin.outcome == Outcome::kExact) {
      twin.outcome = by_the_book;
    }
    if (by_the_book == Outcome::kExact || by_the_book == Outcome::kWithdrawn) {
      return;
    }
    const ShadowCause cause = cause_of(index, predicted[kBookRule], withdrawn);
    ++report_.causes[static_cast<std::size_t>(cause)];
    const bool unexplained = cause == ShadowCause::kUnexplained;
    if (unexplained && report_.first_unexplained_context.empty()) {
      report_.first_unexplained_context = context_.items();
      report_.first_unexplained_record = report_.records - 1;
    }
    std::size_t& listed = unexplained ? unexplained_listed_ : explained_listed_;
    if (listed < opts_.max_disagreements) {
      ++listed;
      report_.disagreements.push_back(ShadowDisagreement{report_.records - 1, twin.order_id,
                                                         twin.side, twin.price,
                                                         predicted[kBookRule], twin.filled, cause});
    }
  }

  [[nodiscard]] ShadowCause cause_of(std::uint32_t index, std::uint64_t predicted,
                                     bool withdrawn) const {
    const Twin& twin = twins_[index];
    const bool early = predicted > twin.filled;
    if (early && overtaken_by_its_refresh_partner(index)) {
      return ShadowCause::kRefreshOrder;
    }
    if (const auto* level = evidence_.find(twin.side, twin.price)) {
      if (level->unplaced) {
        return ShadowCause::kUnplacedFill;
      }
      // Lots nobody was named for can only add to what reaches a twin.
      if (level->unattributed && predicted >= twin.filled) {
        return ShadowCause::kUnattributed;
      }
    }
    const bool through = evidence_.traded_through(twin.side, twin.price);
    if (early && through) {
      return ShadowCause::kPriorityBreach;
    }
    // The feed's limit only where no fill went past the order. Where one did, the
    // venue had reached it and the prediction was wrong.
    if (withdrawn && predicted == twin.filled && !through &&
        !evidence_.passed(twin.side, twin.price, twin.stamp[kBookRule])) {
      return ShadowCause::kWithdrawnUnreached;
    }
    return ShadowCause::kUnexplained;
  }

  /// Whether the venue filled an iceberg refreshed alongside this one that the
  /// book has behind it.
  [[nodiscard]] bool overtaken_by_its_refresh_partner(std::uint32_t index) const {
    const Twin& twin = twins_[index];
    if (twin.refreshed_with == 0) {
      return false;
    }
    for (std::uint32_t other = 0; other < twins_.size(); ++other) {
      const Twin& o = twins_[other];
      if (other != index && o.live && o.was_filled && o.refreshed_with == twin.refreshed_with &&
          o.side == twin.side && o.price == twin.price &&
          o.stamp[kBookRule] > twin.stamp[kBookRule]) {
        return true;
      }
    }
    return false;
  }

  void reconcile() {
    std::sort(touched_.begin(), touched_.end());
    touched_.erase(std::unique(touched_.begin(), touched_.end()), touched_.end());
    std::sort(added_.begin(), added_.end());
    refreshed_.clear();
    for (const std::uint64_t order_id : touched_) {
      const std::optional<RestingView> now = resting(order_id);
      const bool added = std::binary_search(added_.begin(), added_.end(), order_id);
      if (const auto found = by_id_.find(order_id); found != by_id_.end()) {
        if (now && !added) {
          follow(found->second, *now);
          continue;
        }
        retire(found->second);
      }
      if (!added) {
        continue;
      }
      ++report_.orders;
      if (!now) {
        ++report_.excluded_never_rested;
      } else if (!continuous_) {
        ++report_.excluded_outside_trading;
      } else {
        start(order_id, *now);
      }
    }
    for (const std::uint32_t index : refreshed_) {
      for (const std::uint32_t other : refreshed_) {
        if (other != index && twins_[other].side == twins_[index].side &&
            twins_[other].price == twins_[index].price) {
          twins_[index].refreshed_with = event_;
        }
      }
    }
    touched_.clear();
    added_.clear();
  }

  void start(std::uint64_t order_id, const RestingView& now) {
    std::uint32_t index = free_;
    if (index != kNoTwin) {
      free_ = twins_[index].next_free;
    } else {
      index = static_cast<std::uint32_t>(twins_.size());
      twins_.emplace_back();
    }
    twins_[index] = Twin{};
    twins_[index].order_id = order_id;
    twins_[index].live = true;
    by_id_.emplace(order_id, index);
    ++report_.twins;
    place(index, now, {now.stamp, now.stamp, now.stamp});
  }

  void place(std::uint32_t index, const RestingView& now,
             const std::array<std::uint64_t, kModifyRules>& stamps) {
    Twin& twin = twins_[index];
    twin.side = now.side;
    twin.price = now.price;
    twin.shown = now.size;
    twin.stamp = stamps;
    for (std::size_t rule = 0; rule < kModifyRules; ++rule) {
      twin.slot[rule] = QueuePositions::kNoSlot;
      for (std::size_t earlier = 0; earlier < rule; ++earlier) {
        if (stamps[earlier] == stamps[rule]) {
          twin.slot[rule] = twin.slot[earlier];
        }
      }
      if (twin.slot[rule] == QueuePositions::kNoSlot) {
        twin.slot[rule] = kernel_.place(now.side, now.price, stamps[rule], index, twin.order_id);
      }
    }
  }

  void lift(const Twin& twin) {
    for (std::size_t rule = 0; rule < kModifyRules; ++rule) {
      bool shared = false;
      for (std::size_t earlier = 0; earlier < rule; ++earlier) {
        shared = shared || twin.slot[earlier] == twin.slot[rule];
      }
      if (!shared) {
        kernel_.remove(twin.slot[rule]);
      }
    }
  }

  void follow(std::uint32_t index, const RestingView& now) {
    Twin& twin = twins_[index];
    if (!twin.modified) {
      twin.shown = now.size;
      return;
    }
    if (!twin.ever_modified) {
      twin.ever_modified = true;
      ++report_.modified_twins;
    }
    const bool restamped = now.stamp != twin.stamp[kBookRule];
    // A price change loses priority under every rule.
    std::array<std::uint64_t, kModifyRules> stamps{now.stamp, now.stamp, now.stamp};
    if (!twin.moved) {
      stamps[kNeverRule] = twin.stamp[kNeverRule];
      stamps[kAlwaysRule] = twin.back_stamp;
    }
    if (restamped) {
      twin.refreshed_with = 0;
      if (!twin.moved && twin.was_filled) {
        refreshed_.push_back(index);
      }
    }
    lift(twin);
    place(index, now, stamps);
    twin.modified = false;
    twin.moved = false;
  }

  void retire(std::uint32_t index, bool lift_places = true) {
    Twin& twin = twins_[index];
    switch (twin.outcome) {
      case Outcome::kUntested:
        ++report_.twins_untested;
        break;
      case Outcome::kExact:
        ++report_.twins_exact;
        break;
      case Outcome::kWithdrawn:
        ++report_.twins_withdrawn;
        break;
      case Outcome::kEarly:
        ++report_.twins_early;
        break;
      case Outcome::kLate:
        ++report_.twins_late;
        break;
    }
    if (lift_places) {
      lift(twin);
    }
    by_id_.erase(twin.order_id);
    twin.live = false;
    twin.next_free = free_;
    free_ = index;
  }

  /// Trading stopped or the book was cleared: no twin has an order to stand for.
  void cut_short() {
    for (std::uint32_t index = 0; index < twins_.size(); ++index) {
      if (twins_[index].live) {
        ++report_.twins_cut_short;
        retire(index, false);
      }
    }
    kernel_.clear();
    seen_.clear();
  }

  const B* book_;
  Options opts_;
  SessionGate gate_;
  ShadowReport report_{};
  Kernel kernel_;

  std::vector<Twin> twins_;
  std::uint32_t free_ = kNoTwin;
  std::unordered_map<std::uint64_t, std::uint32_t> by_id_;

  std::vector<std::uint32_t> seen_;
  std::vector<std::uint32_t> refreshed_;
  std::vector<std::uint64_t> touched_;
  std::vector<std::uint64_t> added_;

  Evidence evidence_;
  std::size_t explained_listed_ = 0;
  std::size_t unexplained_listed_ = 0;
  std::uint64_t aggressor_ = 0;
  bool printed_ = false;
  std::uint64_t event_ = 0;
  std::int64_t venue_now_ = kNotStarted;
  bool event_open_ = false;
  bool continuous_ = false;

  ContextRing<MboMsg, kContextDepth> context_;
};

}  // namespace bookreplay

#endif  // BOOKREPLAY_SHADOW_VALIDATION_HPP
