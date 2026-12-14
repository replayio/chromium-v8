#include "src/replay/weak-refs.h"

#include <vector>

#include "include/replayio.h"
#include "src/execution/isolate.h"
#include "src/handles/global-handles-inl.h"
#include "src/heap/factory-inl.h"
#include "src/objects/fixed-array-inl.h"
#include "src/objects/js-weak-refs-inl.h"
#include "src/objects/maybe-object-inl.h"
#include "src/replay/replay-isolate-data.h"
#include "src/replay/replayio.h"

namespace v8 {
namespace replayio {

namespace i = internal;

namespace {

bool Enabled() {
  return recordreplay::IsRecordingOrReplaying("weak-ref-collection");
}

constexpr int kBlockSize = 256;

// Scan only when the index has doubled since the last sweep. This amortizes
// the scan over new WeakRefs even when every block stays live.
void SweepEmptyBlocks(ReplayIsolateData::WeakRefIndex& index) {
  if (index.blocks.size() < index.sweep_at) return;
  std::erase_if(index.blocks, [](const auto& entry) {
    auto block = entry.second;
    for (int slot = 0; slot < kBlockSize; ++slot) {
      if (block->get(slot).IsWeak()) return false;
    }
    i::GlobalHandles::Destroy(block.location());
    return true;
  });
  index.sweep_at = 2 * (index.blocks.size() + 1);
}

}  // namespace

void ReplayWeakRefs::OnConstruct(i::Isolate* isolate,
                                 i::DirectHandle<i::JSWeakRef> weak_ref) {
  if (!Enabled() || !AreEventsAvailable()) return;

  ReplayIsolateData* data = isolate->EnsureReplayData();
  int id = data->NewWeakRefId();
  recordreplay::Assert("WeakRef.construct %d", id);
  weak_ref->set_record_replay_id(id);

  if (!recordreplay::IsReplaying()) return;

  auto& index = data->weak_ref_index();
  int number = (id - 1) / kBlockSize;
  int slot = (id - 1) % kBlockSize;
  if (slot == 0) {
    SweepEmptyBlocks(index);
    auto array = isolate->factory()->NewWeakFixedArray(kBlockSize,
                                                       i::AllocationType::kOld);
    auto block = isolate->global_handles()->Create(*array);
    CHECK(index.blocks.emplace(number, block).second);
  }
  auto it = index.blocks.find(number);
  CHECK(it != index.blocks.end());
  it->second->set(slot, i::MakeWeak(*weak_ref));
}

void ReplayWeakRefs::OnTargetCleared(i::Isolate* isolate,
                                     i::Tagged<i::JSWeakRef> weak_ref) {
  // Runs inside the GC, so this only notes the id for the next poll.
  int id = weak_ref->record_replay_id();
  if (!id) return;
  ReplayIsolateData* data = isolate->replay_data();
  if (!data) return;
  data->cleared_weak_refs().push_back(id);
}

void ReplayWeakRefs::TakeCleared(i::Isolate* isolate, std::vector<int>* ids) {
  ids->swap(isolate->replay_data()->cleared_weak_refs());
}

void ReplayWeakRefs::ClearTargets(i::Isolate* isolate,
                                  const std::vector<int>& ids) {
  ReplayIsolateData* data = isolate->replay_data();
  const auto& blocks = data->weak_ref_index().blocks;
  for (int id : ids) {
    CHECK(data->IsKnownWeakRefId(id));
    // The replay's GC may have collected the WeakRef and the index may have
    // already dropped its block.
    auto it = blocks.find((id - 1) / kBlockSize);
    if (it == blocks.end()) continue;
    auto block = it->second;
    int slot = (id - 1) % kBlockSize;
    i::Tagged<i::HeapObject> weak_ref;
    if (block->get(slot).GetHeapObjectIfWeak(&weak_ref)) {
      i::Cast<i::JSWeakRef>(weak_ref)->set_target(
          i::ReadOnlyRoots(isolate).undefined_value());
      // A cleared target never needs another lookup, even if its WeakRef lives.
      block->set(slot, i::ClearedValue());
    }
  }
}

}  // namespace replayio
}  // namespace v8
