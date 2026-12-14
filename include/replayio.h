// Copyright (c) 2024 Record Replay Inc.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// API for interacting with the record/replay driver.
// Some parts are still in v8.h and still need to be migrated.


#ifndef INCLUDE_RECORD_REPLAY_H_
#define INCLUDE_RECORD_REPLAY_H_

#include "v8.h"

namespace v8 {
namespace replayio {

struct AutoPassThroughEvents {
  AutoPassThroughEvents() { v8::recordreplay::BeginPassThroughEvents(); }
  ~AutoPassThroughEvents() { v8::recordreplay::EndPassThroughEvents(); }
};

struct AutoMarkReplayCode {
  AutoMarkReplayCode() { v8::recordreplay::EnterReplayCode(); }
  ~AutoMarkReplayCode() { v8::recordreplay::ExitReplayCode(); }

  AutoMarkReplayCode(const AutoMarkReplayCode&) = delete;
  AutoMarkReplayCode& operator=(const AutoMarkReplayCode&) = delete;
};

struct AutoDisallowEvents {
  AutoDisallowEvents() { Begin(nullptr); }
  explicit AutoDisallowEvents(const char* label, v8::Isolate* = nullptr) {
    Begin(label);
  }
  ~AutoDisallowEvents() { v8::recordreplay::EndDisallowEvents(); }

  AutoDisallowEvents(const AutoDisallowEvents&) = delete;
  AutoDisallowEvents& operator=(const AutoDisallowEvents&) = delete;

 private:
  void Begin(const char* label) {
    if (label) {
      v8::recordreplay::BeginDisallowEventsWithLabel(label);
    } else {
      v8::recordreplay::BeginDisallowEvents();
    }
  }
};

// Lets the embedder describe what the GC did to its own objects at the same
// deterministic points as V8's WeakRefs and FinalizationRegistries, so that
// each of those points records a single value (see src/replay/gc-poll.h).
//
// The embedder's weak callbacks only note what the GC collected. When
// recording, the poll records whether an active participant has notes. Where
// one did, the poll calls Poll() on every active participant on both sides,
// which records/replays the notes and runs the cleanup.
class ReplayGCPollParticipant {
 public:
  virtual ~ReplayGCPollParticipant() = default;

  // Whether the poll records a value on this participant's behalf. Has to be
  // the same when recording and replaying.
  virtual bool IsActive() const = 0;
  // Only called when recording: whether anything was noted since the last
  // Poll().
  virtual bool HasPending() const = 0;
  // Called on every active participant, in the order they were added, after
  // V8's own work. Must not add or remove participants.
  virtual void Poll() = 0;
};

// Where Replay's own previews may call an embedder getter to show the
// property's value in place of its accessor.
enum class ReplayPreviewable {
  // Nowhere: the property stays an accessor for the viewer to call. The
  // default for every getter the embedder doesn't mark.
  kNever = 0,
  // Also in the replay itself, which has to stay faithful to the recording.
  // The getter must call no JS and leave nothing behind that the page's own
  // later read would see differently.
  kAlways = 1,
  // Only after diverging from the recording (in a pause), whose state is
  // thrown away. The getter must still call no JS and reach nothing only the
  // recording can answer, such as a synchronous IPC.
  kWhenDiverged = 2,
};

// Marks |getter|, a template for an attribute getter the embedder installs,
// with where Replay's previews may call it. The mark is part of the template,
// so it holds in a snapshot too. Any getter left kNever stays an accessor in
// Replay's previews, since getters that reached the browser process crashed
// pauses (RUN-1478).
V8_EXPORT void SetReplayPreviewable(Local<FunctionTemplate> getter,
                                    ReplayPreviewable previewable);

// Must be called at deterministic points, on the isolate's thread.
V8_EXPORT void AddReplayGCPollParticipant(Isolate* isolate,
                                          ReplayGCPollParticipant* participant);
V8_EXPORT void RemoveReplayGCPollParticipant(
    Isolate* isolate, ReplayGCPollParticipant* participant);

// What collecting an embedder object does, run at a GC poll instead of by the
// GC, at the poll where the recording's GC was found to have collected it.
//
// - Where the object is made, TrackReplayGCRelease() takes the release and
//   gives the object an id.
// - When the GC collects the object, its finalizer or weak callback calls
//   NoteReplayGCReleaseCollected(), which only notes the id when recording.
// - At the isolate's next GC poll, the release runs on both sides for every id
//   the recording noted, and is then deleted. Releases run after V8's own work
//   and before the participants'.
//
// When replaying, the GC must not collect a tracked object before its release
// runs, or the object's state differs from the recording's there. Keeping it
// alive is up to the release, e.g. by holding it strongly, and ends when the
// release is deleted.
//
// A poll runs Unlink() for every release it runs before any Run(). When
// recording, the GC already removed every collected object from the weak
// collections it was in. A release which does that when replaying does it in
// Unlink(), so that every Run() finds the same collections on both sides.
class ReplayGCRelease {
 public:
  virtual ~ReplayGCRelease() = default;
  // The GC and an owner's teardown can both report the same id.
  void UnlinkOnce() {
    if (unlinked_) return;
    unlinked_ = true;
    Unlink();
  }
  virtual void Unlink() {}
  virtual void Run() = 0;
  // See DropReplayGCReleaseKeepAlive().
  virtual void DropKeepAlive() {}

 private:
  bool unlinked_ = false;
};

// Returns the id to pass to the functions below, or 0 when not recording or
// replaying, or at a point which does not replay. The release is deleted at
// once in the latter case, and the GC is left to handle the object. The label
// names the kind of object in the recording's asserts.
V8_EXPORT int TrackReplayGCRelease(Isolate* isolate,
                                   std::unique_ptr<ReplayGCRelease> release,
                                   const char* label);
// Can be called from any thread, e.g. a sweeper's.
V8_EXPORT void NoteReplayGCReleaseCollected(Isolate* isolate, int id);
// Deletes the release without running it, where the object is deleted, e.g.
// by its owner. Outside a point which replays, the next poll tells the
// replay which ids the recording canceled.
V8_EXPORT void UntrackReplayGCRelease(Isolate* isolate, int id);
// When replaying, lets the release stop keeping its object alive, for a
// release which no longer needs it. Unlike UntrackReplayGCRelease(), the
// release stays, so that both sides have the same releases at each GC poll.
// Does nothing for an id without a release, which includes the release a poll
// is running: deleting it once it returns drops what it keeps.
V8_EXPORT void DropReplayGCReleaseKeepAlive(Isolate* isolate, int id);
// Deletes every release without running it, when the embedder tears down
// what the releases refer to. Nothing is tracked afterwards.
V8_EXPORT void ClearReplayGCReleases(Isolate* isolate);
// Runs the releases the recording's GC collected so far, without waiting for
// the next GC poll, e.g. before reading state they change. Does nothing while
// a GC poll runs.
V8_EXPORT void PollReplayGCReleases(Isolate* isolate);

}  // namespace replayio
}  // namespace v8

#endif  // INCLUDE_RECORD_REPLAY_H_
