// The status file a tool merges into an mbo replay, and the check that the
// two belong together.

#ifndef BOOKREPLAY_TOOLS_SESSION_HPP
#define BOOKREPLAY_TOOLS_SESSION_HPP

#include "bookreplay/dbn.hpp"
#include "bookreplay/dbn_reader.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

namespace bookreplay::tools {

/// Without this, the next day's status file merges without complaint: it opens
/// by carrying every instrument forward at the prior evening's open, which is
/// inside this file, so a run gated on it covers that tail and reports
/// nothing wrong with the rest. The previous day's file already fails loudly
/// on its own.
inline void require_coverage(const DbnMetadata& status, const DbnMetadata& mbo) {
  constexpr std::uint64_t kOpenEnded = std::numeric_limits<std::uint64_t>::max();
  if (status.schema && *status.schema != kSchemaStatus) {
    throw BookreplayError("expected the status schema (" + std::to_string(kSchemaStatus) +
                          "), found schema " + std::to_string(*status.schema));
  }
  if (status.dataset != mbo.dataset) {
    throw BookreplayError("the status file is from dataset " + status.dataset + ", not " +
                          mbo.dataset);
  }
  if (status.start > mbo.start) {
    throw BookreplayError(
        "the status file starts later than the mbo file; the records before it would be gated "
        "out and still report ok");
  }
  if (status.end.value_or(kOpenEnded) < mbo.end.value_or(kOpenEnded)) {
    throw BookreplayError(
        "the status file ends earlier than the mbo file; the records after it would be gated "
        "out and still report ok");
  }
}

inline std::vector<StatusMsg> read_status(const std::string& path, const DbnMetadata& mbo_meta) {
  DbnReader reader{std::filesystem::path{path}};
  require_coverage(reader.metadata(), mbo_meta);
  std::vector<StatusMsg> out;
  while (const RecordHeader* hd = reader.next()) {
    if (const StatusMsg* status = record_cast<StatusMsg>(*hd)) {
      out.push_back(*status);
    }
  }
  // The venue changes state at ts_event, so that is the merge key. The file
  // arrives in ts_recv order, which trails it; sorting says which of the two
  // this depends on.
  std::stable_sort(out.begin(), out.end(), [](const StatusMsg& a, const StatusMsg& b) {
    return a.hd.ts_event < b.hd.ts_event;
  });
  return out;
}

}  // namespace bookreplay::tools

#endif  // BOOKREPLAY_TOOLS_SESSION_HPP
