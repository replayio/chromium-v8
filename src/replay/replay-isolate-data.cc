#include "src/replay/replay-isolate-data.h"

#include "include/replayio.h"
#include "src/handles/global-handles.h"

namespace v8 {
namespace replayio {

ReplayIsolateData::~ReplayIsolateData() {
  for (const auto& [number, block] : weak_ref_index_.blocks) {
    internal::GlobalHandles::Destroy(block.location());
  }
}

}  // namespace replayio
}  // namespace v8
