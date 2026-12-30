// Writes a made-up day as the three DBN files the book and fill tools take.
// The days those tools are for are licensed and never in the tree, so this is
// what lets the test suite run them at all: on a stream a first-in-first-out
// venue could have published, on which every one of them has to pass.

#include "bookreplay/dbn.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ios>
#include <system_error>
#include <vector>

#include "dbn_encoder.hpp"
#include "fifo_stream.hpp"
#include "toy_stream.hpp"

namespace {

using namespace bookreplay;

constexpr const char* kDataset = "GLBX.MDP3";

bool write(const std::filesystem::path& path, const std::vector<std::byte>& bytes) {
  std::ofstream out{path, std::ios::binary};
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  return static_cast<bool>(out);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) {
    std::fputs("usage: synthetic_day <directory>\n", stderr);
    return 2;
  }
  const std::filesystem::path dir{argv[1]};
  std::error_code failed;
  std::filesystem::create_directories(dir, failed);
  if (failed) {
    std::fprintf(stderr, "synthetic_day: cannot create %s: %s\n", dir.string().c_str(),
                 failed.message().c_str());
    return 1;
  }

  const std::vector<MboMsg> records = testing::as_events(testing::fifo_stream(20'000));
  const std::uint32_t instrument_id = records.front().hd.instrument_id;
  const std::uint64_t start = testing::kBaseTs;
  const std::uint64_t end = records.back().ts_recv + 1;

  testing::DbnEncoder mbo;
  mbo.dataset(kDataset).schema(kSchemaMbo).window(start, end);
  for (const MboMsg& rec : records) {
    mbo.add(rec);
  }

  // Trading since before the file opens, as a real day's status file says of
  // a session that began the evening before.
  testing::DbnEncoder status;
  status.dataset(kDataset).schema(kSchemaStatus).window(start, end);
  status.add(testing::status(instrument_id, kStatusActionTrading, kTriStateYes, kTriStateYes,
                             start - 1'000'000'000));

  testing::DbnEncoder definition;
  definition.dataset(kDataset).schema(kSchemaDefinition).window(start, end);
  definition.add(testing::outright(instrument_id, "NQU6"));

  const bool written = write(dir / "day.mbo.dbn", mbo.encode()) &&
                       write(dir / "day.status.dbn", status.encode()) &&
                       write(dir / "day.definition.dbn", definition.encode());
  if (!written) {
    std::fprintf(stderr, "synthetic_day: cannot write to %s\n", dir.string().c_str());
    return 1;
  }
  return 0;
}
