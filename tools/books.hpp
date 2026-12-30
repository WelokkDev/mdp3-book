// The --book choice, and the definitions a tool reads: for the fast book's
// ticks, for its own grid check, and to say which instrument it was given.

#ifndef BOOKREPLAY_TOOLS_BOOKS_HPP
#define BOOKREPLAY_TOOLS_BOOKS_HPP

#include "bookreplay/book.hpp"
#include "bookreplay/dbn_reader.hpp"
#include "bookreplay/definition.hpp"
#include "bookreplay/fast_book.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>

namespace bookreplay::tools {

enum class BookChoice : std::uint8_t { kReference, kFast };

inline bool parse_book(const char* text, BookChoice& out) {
  if (std::strcmp(text, "reference") == 0) {
    out = BookChoice::kReference;
    return true;
  }
  if (std::strcmp(text, "fast") == 0) {
    out = BookChoice::kFast;
    return true;
  }
  return false;
}

inline InstrumentCatalog read_catalog(const std::string& path, const DbnMetadata& data) {
  DbnReader reader{std::filesystem::path{path}};
  require_definitions_for(reader.metadata(), data);
  return read_definitions(reader);
}

inline constexpr const char* kFastNeedsDefinition =
    "the fast book places each price by its instrument's tick, which only --definition supplies";

/// An instrument listed without a usable increment is left out, so its first
/// order fails the replay instead of landing on a grid nobody published.
inline void set_tick_sizes(FastBook& book, const InstrumentCatalog& catalog) {
  for (const auto& [instrument_id, tick_size] : catalog.tick_sizes()) {
    book.set_tick_size(instrument_id, tick_size);
  }
}

/// The reference book takes any price, so it has nothing to be told.
inline void set_tick_sizes(Book&, const InstrumentCatalog&) noexcept {}

/// Hands `use` a fresh book of the kind chosen. A book cannot be rewound, so
/// a tool that replays a day twice asks twice.
template <typename Use>
auto with_book(BookChoice choice, const InstrumentCatalog& catalog, Use&& use) {
  if (choice == BookChoice::kFast) {
    FastBook book;
    set_tick_sizes(book, catalog);
    return use(book);
  }
  Book book;
  return use(book);
}

/// Throws DefinitionError listing what the file does define, which is how
/// someone finds the id they meant.
inline const InstrumentDefinition& definition_of(const InstrumentCatalog& catalog,
                                                 std::uint32_t instrument_id) {
  if (const InstrumentDefinition* def = catalog.find(instrument_id)) {
    return *def;
  }
  std::string defined;
  for (const std::uint32_t id : catalog.instruments()) {
    defined += defined.empty() ? "; it defines " : ", ";
    defined += std::to_string(id) + " " + catalog.at(id).raw_symbol;
  }
  throw DefinitionError("instrument " + std::to_string(instrument_id) +
                        " is not in the definition file" +
                        (defined.empty() ? std::string{", which defines nothing"} : defined));
}

}  // namespace bookreplay::tools

#endif  // BOOKREPLAY_TOOLS_BOOKS_HPP
