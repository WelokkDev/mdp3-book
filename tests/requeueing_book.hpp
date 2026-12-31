#ifndef BOOKREPLAY_TESTS_REQUEUEING_BOOK_HPP
#define BOOKREPLAY_TESTS_REQUEUEING_BOOK_HPP

#include "bookreplay/book.hpp"
#include "bookreplay/book_view.hpp"
#include "bookreplay/dbn.hpp"
#include "bookreplay/depth.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace bookreplay::testing {

/// Re-queues every modify, a mistake no aggregate view can see.
class RequeueingBook {
 public:
  void apply(const MboMsg& rec) {
    if (action_of(rec) != Action::kModify || !book_.contains(rec.hd.instrument_id, rec.order_id)) {
      book_.apply(rec);
      return;
    }
    MboMsg cancel = rec;
    cancel.action = static_cast<char>(Action::kCancel);
    MboMsg add = rec;
    add.action = static_cast<char>(Action::kAdd);
    book_.apply(cancel);
    book_.apply(add);
    ++split_;
  }

  [[nodiscard]] std::uint64_t mutation_count() const { return book_.mutation_count() - split_; }

  [[nodiscard]] std::uint64_t unknown_modifies() const { return book_.unknown_modifies(); }

  [[nodiscard]] std::uint64_t duplicate_adds() const { return book_.duplicate_adds(); }

  [[nodiscard]] std::size_t order_count() const { return book_.order_count(); }

  [[nodiscard]] std::vector<std::uint32_t> instruments() const { return book_.instruments(); }

  [[nodiscard]] std::uint64_t queue_ahead(std::uint32_t instrument_id,
                                          std::uint64_t order_id) const {
    return book_.queue_ahead(instrument_id, order_id);
  }

  [[nodiscard]] std::uint64_t last_stamp() const noexcept { return book_.last_stamp(); }

  [[nodiscard]] std::int64_t best_bid(std::uint32_t instrument_id) const {
    return book_.best_bid(instrument_id);
  }

  [[nodiscard]] std::int64_t best_ask(std::uint32_t instrument_id) const {
    return book_.best_ask(instrument_id);
  }

  friend Depth10 top_ten(const RequeueingBook& b, std::uint32_t instrument_id) {
    return top_ten(b.book_, instrument_id);
  }

  friend std::optional<RestingView> resting_view(const RequeueingBook& b,
                                                 std::uint32_t instrument_id,
                                                 std::uint64_t order_id) {
    return resting_view(b.book_, instrument_id, order_id);
  }

  friend std::optional<LevelView> level_view(const RequeueingBook& b, std::uint32_t instrument_id,
                                             Side side, std::int64_t price) {
    return level_view(b.book_, instrument_id, side, price);
  }

  friend std::vector<LevelView> ladder_view(const RequeueingBook& b, std::uint32_t instrument_id,
                                            Side side) {
    return ladder_view(b.book_, instrument_id, side);
  }

  friend std::vector<std::uint64_t> queue_view(const RequeueingBook& b, std::uint32_t instrument_id,
                                               Side side, std::int64_t price) {
    return queue_view(b.book_, instrument_id, side, price);
  }

 private:
  Book book_;
  std::uint64_t split_ = 0;
};

}  // namespace bookreplay::testing

#endif  // BOOKREPLAY_TESTS_REQUEUEING_BOOK_HPP
