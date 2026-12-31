#include "bookreplay/fill_oracle.hpp"

#include <algorithm>
#include <array>

namespace bookreplay {

namespace {

struct Field {
  const char* name;
  std::int64_t reference;
  std::int64_t candidate;
};

// Trips on any new field wider than the padding it could hide in.
static_assert(sizeof(Fill) == 80, "compare the new Fill field in fields_of");

[[nodiscard]] std::array<Field, 15> fields_of(const Fill& a, const Fill& b) noexcept {
  const auto wide = [](auto value) { return static_cast<std::int64_t>(value); };
  return {{{"seq", wide(a.seq), wide(b.seq)},
           {"order_id", wide(a.order_id), wide(b.order_id)},
           {"oco_group", wide(a.oco_group), wide(b.oco_group)},
           {"ts_ns", a.ts_ns, b.ts_ns},
           {"ts_event", a.ts_event, b.ts_event},
           {"price", a.price, b.price},
           {"price_ticks", a.price_ticks, b.price_ticks},
           {"qty", wide(a.qty), wide(b.qty)},
           {"remaining", wide(a.remaining), wide(b.remaining)},
           {"print_size", wide(a.print_size), wide(b.print_size)},
           {"sequence", wide(a.sequence), wide(b.sequence)},
           {"walk_level", wide(a.walk_level), wide(b.walk_level)},
           {"side", wide(a.side), wide(b.side)},
           {"aggressor", wide(a.aggressor), wide(b.aggressor)},
           {"reason", wide(a.reason), wide(b.reason)}}};
}

}  // namespace

std::optional<FillDifference> first_fill_difference(std::span<const Fill> reference,
                                                    std::span<const Fill> candidate) noexcept {
  const std::size_t shared = std::min(reference.size(), candidate.size());
  for (std::size_t i = 0; i < shared; ++i) {
    for (const Field& f : fields_of(reference[i], candidate[i])) {
      if (f.reference != f.candidate) {
        return FillDifference{i, f.name, f.reference, f.candidate};
      }
    }
  }
  if (reference.size() != candidate.size()) {
    return FillDifference{shared, "count", static_cast<std::int64_t>(reference.size()),
                          static_cast<std::int64_t>(candidate.size())};
  }
  return std::nullopt;
}

}  // namespace bookreplay
