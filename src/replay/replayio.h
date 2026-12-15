#ifndef V8_REPLAY_REPLAYIO_H_
#define V8_REPLAY_REPLAYIO_H_

#include "include/v8-promise.h"
#include "src/handles/handles.h"
#include "src/handles/maybe-handles.h"

namespace v8 {
namespace internal {
class Isolate;
class JSPromise;
class JSReceiver;
class PromiseCapability;
class String;

// Whether promise hooks and thenable adoptions report to the dependency graph
// (RecordReplayOnPromiseHook, AddPromiseDependencyGraphAdoption), on this
// thread. Defined in api.cc.
bool RecordReplayReportsPromises();

// Promise builtins take shortcuts that skip promises only a hook could see.
// Those reported here keep the dependency graph the same as without the
// shortcuts, and are not JSPromises, so that hooks enabled later don't see
// them. Defined in debug.cc.

// Reports a promise skipped by a reaction on {value}, and returns the
// capability to give the reaction. Its throwaway object stands for the promise,
// and its functions do nothing.
DirectHandle<PromiseCapability> RecordReplayNewThrowawayCapability(
    Isolate* isolate, DirectHandle<Object> value,
    DirectHandle<Object> outer_promise);
bool RecordReplayIsThrowaway(Isolate* isolate, Tagged<HeapObject> object);
void RecordReplayOnThrowawayHook(Isolate* isolate, PromiseHookType type,
                                 DirectHandle<JSReceiver> throwaway);

// Reports the promise that calling {thenable}.then() would have created. The
// reaction that settles {promise} then runs on its behalf.
void RecordReplayOnThenableJobShortcut(Isolate* isolate,
                                       DirectHandle<JSPromise> promise,
                                       DirectHandle<JSReceiver> thenable);
}  // namespace internal

namespace replayio {

// Whether the current point replays, so that values can be recorded/replayed
// and ids handed out consistently.
bool AreEventsAvailable();

// Records a string's UTF-16 code units when recording and returns a string
// made of the recorded ones when replaying. Any string comes back unchanged
// when recording: NULs and unpaired surrogates are kept. An empty MaybeHandle
// is returned as it is and records nothing.
v8::internal::Handle<v8::internal::String> RecordReplayStringHandle(
    const char* why, v8::internal::Isolate* isolate,
    v8::internal::Handle<v8::internal::String> input);

v8::internal::MaybeHandle<v8::internal::String> RecordReplayStringHandle(
    const char* why, v8::internal::Isolate* isolate,
    v8::internal::MaybeHandle<v8::internal::String> input);

}  // namespace replayio
}  // namespace v8

#endif  // V8_REPLAY_REPLAYIO_H_
