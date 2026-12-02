#ifndef V8_REPLAY_REPLAYIO_H_
#define V8_REPLAY_REPLAYIO_H_

#include <cmath>
#include <limits>

#include "src/handles/handles.h"
#include "src/handles/maybe-handles.h"

namespace v8 {
namespace internal {
class Isolate;
class String;

// Whether promise hooks and thenable adoptions report to the dependency graph
// (RecordReplayOnPromiseHook, AddPromiseDependencyGraphAdoption), on this
// thread. Defined in api.cc.
bool RecordReplayReportsPromises();

// Defined in api.cc.
extern bool gRecordReplayIsRecordingOrReplaying;

// An invalid operation such as Infinity - Infinity gives the CPU's default NaN,
// which is positive on arm64 and negative on x86-64. Storing a NaN into an
// ArrayBuffer as a float shows its bits to the page, and fingerprinting scripts
// read the sign that way, so a recording made on arm64 (macOS) would read other
// bytes when it is replayed on x86-64 (Linux). While recording or replaying,
// every float typed array element store and DataView float setter writes this
// one positive quiet NaN for any NaN instead. That is the NaN arm64 computes,
// so on arm64 only NaNs with other bits, such as ones read from bytes, change.
//
// The C++ runtime calls this function. The builtins, IC handlers and optimizing
// tiers canonicalize at their own choke points:
// CodeStubAssembler::RecordReplayCanonicalizeNaN, Maglev's
// RecordReplayCanonicalizeNaN and
// turboshaft::AssemblerOpInterface::RecordReplayCanonicalizeNaN.
//
// WebAssembly's float stores and reinterpretations are not canonicalized, nor
// are floats that embedder C++ code writes into ArrayBuffers.
inline double RecordReplayCanonicalizeNaN(double value) {
  if (V8_UNLIKELY(std::isnan(value)) && gRecordReplayIsRecordingOrReplaying) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  return value;
}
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
