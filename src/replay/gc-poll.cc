#include "src/replay/gc-poll.h"

#include <algorithm>
#include <vector>

#include "include/replayio.h"
#include "src/execution/isolate.h"
#include "src/handles/handles-inl.h"
#include "src/replay/finalization-registry.h"
#include "src/replay/replay-isolate-data.h"
#include "src/replay/replayio.h"
#include "src/replay/weak-refs.h"

namespace v8 {
namespace replayio {

namespace i = internal;

namespace {

constexpr uintptr_t kPostCleanupTask = 1 << 0;
constexpr uintptr_t kCollectedRegistries = 1 << 1;
constexpr uintptr_t kClearedWeakRefs = 1 << 2;
constexpr uintptr_t kEmbedderPending = 1 << 3;
constexpr uintptr_t kCollectedGCReleases = 1 << 4;

void RecordReplayIds(const char* why, std::vector<int>* ids) {
  ids->resize(recordreplay::RecordReplayValue(why, ids->size()));
  if (ids->empty()) return;
  recordreplay::RecordReplayBytes(why, ids->data(), ids->size() * sizeof(int));
}

// Positive ids report collections. A negative id cancels a release without
// running it, even if the same batch also reports the collection.
void QueueGCRelease(ReplayIsolateData* data, int id) {
  base::MutexGuard lock(&data->collected_gc_releases_mutex());
  data->collected_gc_releases().push_back(id);
  data->has_collected_gc_releases().store(true, std::memory_order_relaxed);
}

void TakeCollectedGCReleases(ReplayIsolateData* data, std::vector<int>* ids) {
  // Most polls find nothing. An id a sweeper thread notes after this check is
  // taken by the next poll.
  if (!data->has_collected_gc_releases().load(std::memory_order_relaxed)) {
    return;
  }
  base::MutexGuard lock(&data->collected_gc_releases_mutex());
  ids->swap(data->collected_gc_releases());
  data->has_collected_gc_releases().store(false, std::memory_order_relaxed);
}

// Runs and deletes the releases with these ids. An id without a release was
// untracked since the GC collected its object.
void RunGCReleases(i::Isolate* isolate, const std::vector<int>& ids) {
  if (ids.empty()) return;
  ReplayIsolateData* data = isolate->replay_data();
  i::HandleScope scope(isolate);
  auto& releases = data->gc_releases();
  // Cancel before unlinking anything, regardless of notification order.
  for (int id : ids) {
    if (id < 0) releases.erase(-id);
  }
  for (int id : ids) {
    if (id < 0) continue;
    auto it = releases.find(id);
    if (it != releases.end() && it->second) it->second->UnlinkOnce();
  }
  for (int id : ids) {
    if (id < 0) continue;
    auto it = releases.find(id);
    if (it == releases.end()) continue;
    std::unique_ptr<ReplayGCRelease> release = std::move(it->second);
    releases.erase(it);
    // Untracked at a point which does not replay.
    if (release) release->Run();
  }
}

}  // namespace

void ReplayGCPoll::Poll(i::Isolate* isolate) {
  ReplayIsolateData* data = isolate->replay_data();
  // A participant's cleanup can run embedder code which reaches another poll.
  // That poll does nothing, on both sides.
  if (!data || data->is_gc_polling()) return;
  bool v8_active =
      data->has_registered_weak_cells() || data->has_tracked_weak_refs();
  std::vector<ReplayGCPollParticipant*>& participants =
      data->active_gc_poll_participants();
  participants.clear();
  for (ReplayGCPollParticipant* participant : data->gc_poll_participants()) {
    if (participant->IsActive()) participants.push_back(participant);
  }
  bool releases_active = data->has_gc_releases();
  if (!v8_active && participants.empty() && !releases_active) return;
  if (!AreEventsAvailable()) return;
  data->set_is_gc_polling(true);

  uintptr_t flags = 0;
  std::vector<int> collected_registries;
  std::vector<int> cleared_weak_refs;
  std::vector<int> collected_gc_releases;
  if (recordreplay::IsRecording()) {
    if (v8_active) {
      if (ReplayFinalizationRegistries::ShouldPostCleanupTask(isolate)) {
        flags |= kPostCleanupTask;
      }
      ReplayFinalizationRegistries::TakeCollected(isolate,
                                                  &collected_registries);
      if (!collected_registries.empty()) flags |= kCollectedRegistries;
      ReplayWeakRefs::TakeCleared(isolate, &cleared_weak_refs);
      if (!cleared_weak_refs.empty()) flags |= kClearedWeakRefs;
    }
    for (ReplayGCPollParticipant* participant : participants) {
      if (participant->HasPending()) {
        flags |= kEmbedderPending;
        break;
      }
    }
    if (releases_active) {
      TakeCollectedGCReleases(data, &collected_gc_releases);
      if (!collected_gc_releases.empty()) flags |= kCollectedGCReleases;
    }
  }
  flags = recordreplay::RecordReplayValue("GC.poll", flags);

  if (flags & kCollectedRegistries) {
    RecordReplayIds("GC.poll.collected.registries", &collected_registries);
    if (recordreplay::IsReplaying()) {
      ReplayFinalizationRegistries::ReleaseCollected(isolate,
                                                     collected_registries);
    }
  }
  if (flags & kClearedWeakRefs) {
    RecordReplayIds("GC.poll.cleared.WeakRefs", &cleared_weak_refs);
    if (recordreplay::IsReplaying()) {
      ReplayWeakRefs::ClearTargets(isolate, cleared_weak_refs);
    }
  }
  if (flags & kPostCleanupTask) {
    ReplayFinalizationRegistries::PostCleanupTask(isolate);
  }
  // Before the participants, whose own cleanup can depend on it: node delivers
  // the GC's performance entries after the cleanup of what it collected.
  if (flags & kCollectedGCReleases) {
    RecordReplayIds("GC.poll.collected.releases", &collected_gc_releases);
    RunGCReleases(isolate, collected_gc_releases);
  }
  if (flags & kEmbedderPending) {
    CHECK_WITH_MSG(!participants.empty(),
                   "Recorded GC poll for embedder objects without an active "
                   "participant");
    for (ReplayGCPollParticipant* participant : participants) {
      participant->Poll();
    }
  }
  data->set_is_gc_polling(false);
}

void AddReplayGCPollParticipant(Isolate* isolate,
                                ReplayGCPollParticipant* participant) {
  ReplayIsolateData* data =
      reinterpret_cast<i::Isolate*>(isolate)->EnsureReplayData();
  CHECK(!data->is_gc_polling());
  data->gc_poll_participants().push_back(participant);
}

int TrackReplayGCRelease(Isolate* v8_isolate,
                         std::unique_ptr<ReplayGCRelease> release,
                         const char* label) {
  if (!recordreplay::IsRecordingOrReplaying() || !AreEventsAvailable()) {
    return 0;
  }
  i::Isolate* isolate = reinterpret_cast<i::Isolate*>(v8_isolate);
  ReplayIsolateData* data = isolate->EnsureReplayData();
  // The embedder tore down what releases refer to.
  if (data->are_gc_releases_cleared()) return 0;
  int id = data->NewGCReleaseId();
  recordreplay::Assert("TrackReplayGCRelease %s %d", label, id);
  data->gc_releases().emplace(id, std::move(release));
  return id;
}

void NoteReplayGCReleaseCollected(Isolate* isolate, int id) {
  if (!id || !recordreplay::IsRecording()) return;
  ReplayIsolateData* data =
      reinterpret_cast<i::Isolate*>(isolate)->replay_data();
  // Gone once the heap's tear down has started, whose GCs collect everything.
  if (!data) return;
  QueueGCRelease(data, id);
}

void UntrackReplayGCRelease(Isolate* isolate, int id) {
  if (!id) return;
  ReplayIsolateData* data =
      reinterpret_cast<i::Isolate*>(isolate)->replay_data();
  // Gone once the heap's tear down has started, along with the releases.
  if (!data) return;
  auto it = data->gc_releases().find(id);
  if (it == data->gc_releases().end()) return;
  // Polls record a value only while ids remain. Keep the id until both
  // sides can forget it, even if the owner never reports a collection.
  if (!AreEventsAvailable()) {
    if (it->second && recordreplay::IsRecording()) {
      QueueGCRelease(data, -id);
    }
    it->second.reset();
    return;
  }
  data->gc_releases().erase(it);
}

void DropReplayGCReleaseKeepAlive(Isolate* isolate, int id) {
  if (!id || !recordreplay::IsReplaying()) return;
  ReplayIsolateData* data =
      reinterpret_cast<i::Isolate*>(isolate)->replay_data();
  // Gone once the heap's tear down has started, along with the releases.
  if (!data) return;
  auto it = data->gc_releases().find(id);
  // An id untracked at a point which does not replay has no release left.
  if (it != data->gc_releases().end() && it->second) {
    it->second->DropKeepAlive();
  }
}

void ClearReplayGCReleases(Isolate* isolate) {
  if (!recordreplay::IsRecordingOrReplaying()) return;
  // Also when nothing was tracked yet, so that nothing is afterwards.
  ReplayIsolateData* data =
      reinterpret_cast<i::Isolate*>(isolate)->EnsureReplayData();
  data->set_gc_releases_cleared();
  data->gc_releases().clear();
  base::MutexGuard lock(&data->collected_gc_releases_mutex());
  data->collected_gc_releases().clear();
  data->has_collected_gc_releases().store(false, std::memory_order_relaxed);
}

void PollReplayGCReleases(Isolate* v8_isolate) {
  i::Isolate* isolate = reinterpret_cast<i::Isolate*>(v8_isolate);
  ReplayIsolateData* data = isolate->replay_data();
  // Unlike the GC poll, this runs inside script too, but not while a poll
  // runs: a release which reaches it leaves what it collected to the next one.
  if (!data || data->is_gc_polling() || !data->has_gc_releases() ||
      !AreEventsAvailable()) {
    return;
  }
  data->set_is_gc_polling(true);
  std::vector<int> ids;
  if (recordreplay::IsRecording()) TakeCollectedGCReleases(data, &ids);
  RecordReplayIds("GC.releases", &ids);
  RunGCReleases(isolate, ids);
  data->set_is_gc_polling(false);
}

void RemoveReplayGCPollParticipant(Isolate* isolate,
                                   ReplayGCPollParticipant* participant) {
  ReplayIsolateData* data =
      reinterpret_cast<i::Isolate*>(isolate)->replay_data();
  // Gone once the heap's tear down has started.
  if (!data) return;
  CHECK(!data->is_gc_polling());
  std::vector<ReplayGCPollParticipant*>& participants =
      data->gc_poll_participants();
  participants.erase(
      std::remove(participants.begin(), participants.end(), participant),
      participants.end());
}

}  // namespace replayio
}  // namespace v8
