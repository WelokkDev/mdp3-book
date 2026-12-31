#ifndef BOOKREPLAY_FILL_ORACLE_HPP
#define BOOKREPLAY_FILL_ORACLE_HPP

#include "bookreplay/order.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace bookreplay {

struct FillDifference {
  /// The length of the shorter run when one has more.
  std::size_t index = 0;
  /// "count" when one run has more.
  const char* field = "";
  std::int64_t reference = 0;
  std::int64_t candidate = 0;
};

/// Books that queue an order in different places can agree on every level and
/// top ten. They cannot agree here if its place ever decided a fill.
[[nodiscard]] std::optional<FillDifference> first_fill_difference(
    std::span<const Fill> reference, std::span<const Fill> candidate) noexcept;

}  // namespace bookreplay

#endif  // BOOKREPLAY_FILL_ORACLE_HPP
