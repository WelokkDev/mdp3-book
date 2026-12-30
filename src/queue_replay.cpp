#include "bookreplay/queue_replay.hpp"

#include <string>

#include "hex_byte.hpp"

namespace bookreplay {

void require_fifo(const InstrumentDefinition& instrument) {
  constexpr char kFifo = 'F';
  if (instrument.match_algorithm == kFifo) {
    return;
  }
  throw ReplayError("instrument " + std::to_string(instrument.instrument_id) + " (" +
                    instrument.raw_symbol + ") carries match_algorithm " +
                    hex_byte(static_cast<std::uint8_t>(instrument.match_algorithm)) +
                    ", not 'F': it is not matched first in, first out, so an order there has no " +
                    "one place in a queue");
}

}  // namespace bookreplay
