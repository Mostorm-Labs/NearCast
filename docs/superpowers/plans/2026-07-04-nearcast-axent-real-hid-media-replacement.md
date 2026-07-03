# NearCast Axent Real HID Media Replacement Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace NearCast's production HID path with Axent-owned AXTP HID stream ownership, proving `AXTP HID stream -> axent::MediaFrame -> NearCast MediaCore` before removing legacy HID from the `nearcast` target.

**Architecture:** Keep `axtp-cpp-runtime` as a single-session protocol/runtime building block by exposing a minimal SDK stream callback. Implement the real HID media relay in Axent, where concrete transport ownership belongs. Update NearCast to consume Axent's embedded provider by default, feed `MediaCore` through `AxentMediaBridge`, and remove legacy HID compilation/linking from the production target only after automated and hardware gates pass.

**Tech Stack:** C++17, CMake, CTest, git submodules, AXTP C++ runtime, Axent `libaxent`, NearCast `MediaCore`, Windows HID hardware smoke.

---

## Ground Rules

- Main execution repository: `/Users/qing/Desktop/sources/gitee/NearCast`.
- Current NearCast branch: `codex/nearcast-clean-axtp-runtime-deps`.
- Continue from the current dirty branch. The existing `third_party/axent` submodule pointer change is prerequisite state; do not revert it.
- Axent repository: `/Users/qing/Desktop/sources/gitee/Axent`.
- Axent branch for this work: `codex/axent-hid-media-relay`, created from latest `main`.
- Runtime branch for this work: `codex/clean-runtime-boundaries`, checked out inside `/Users/qing/Desktop/sources/gitee/Axent/third_party/axtp-cpp-runtime`.
- Do not touch unrelated untracked files such as `/Users/qing/Desktop/sources/gitee/Axent/agent/` or `/Users/qing/Desktop/sources/gitee/Axent/axent-parent-runtime-fixture/`.
- Use frequent commits. Each task below ends with a commit in the repository it modifies.
- NearCast on macOS may not fully build the Windows app target. Record local CMake/CTest evidence separately from required Windows hardware smoke evidence.

## File Map

Runtime submodule:

- `/Users/qing/Desktop/sources/gitee/Axent/third_party/axtp-cpp-runtime/include/sdk/axtp_client.hpp`  
  Add a minimal `setStreamHandler()` API that forwards single-session stream payloads from the runtime broker.
- `/Users/qing/Desktop/sources/gitee/Axent/third_party/axtp-cpp-runtime/tests/sdk/sdk_smoke_test.cpp`  
  Cover that injected stream payloads reach the SDK stream handler.

Axent:

- `/Users/qing/Desktop/sources/gitee/Axent/include/axent/adapters/axtp_adapter.hpp`  
  Add media callback/configuration surface for the real AXTP adapter.
- `/Users/qing/Desktop/sources/gitee/Axent/src/adapters/axtp_adapter.cpp`  
  Translate AXTP stream payloads into `axent::MediaFrame`, map codecs/kinds, and keep diagnostics.
- `/Users/qing/Desktop/sources/gitee/Axent/include/axent/host/axent_host.hpp`  
  Add the host-to-adapter media sink glue needed by embedded consumers.
- `/Users/qing/Desktop/sources/gitee/Axent/src/host/axent_host.cpp`  
  Bind media leases to the AXTP adapter and publish received frames into the correct relay.
- `/Users/qing/Desktop/sources/gitee/Axent/tests/axtp_real_adapter_test.cpp`  
  Add scripted transport tests for video/audio stream frame publication.
- `/Users/qing/Desktop/sources/gitee/Axent/tests/axent_host_test.cpp`  
  Cover AxentHost real adapter media relay with scripted transport.

NearCast:

- `/Users/qing/Desktop/sources/gitee/NearCast/third_party/axent`  
  Update submodule pointer to the Axent branch commit after Axent work passes.
- `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/AxentMediaBridge.h`
- `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/AxentMediaBridge.cpp`  
  Preserve frame metadata and expose bridge counters needed for hardware smoke.
- `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/EmbeddedAxentSource.h`
- `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/EmbeddedAxentSource.cpp`  
  Start Axent with the real AXTP adapter, own a NearCast `MediaCore`, create the media consumer, run the read loop, and feed `MediaCore`.
- `/Users/qing/Desktop/sources/gitee/NearCast/src/App.h`
- `/Users/qing/Desktop/sources/gitee/NearCast/src/App.cpp`
- `/Users/qing/Desktop/sources/gitee/NearCast/src/main.cpp`  
  Make Axent the default HID provider and stop constructing legacy HID in the default path.
- `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt`  
  Remove legacy HID from the production `nearcast` target and remove direct concrete runtime transport links.
- `/Users/qing/Desktop/sources/gitee/NearCast/tests/axent_media_bridge_test.cpp`
- `/Users/qing/Desktop/sources/gitee/NearCast/tests/embedded_axent_source_test.cpp`
- `/Users/qing/Desktop/sources/gitee/NearCast/tests/cmake/verify_axent_hid_boundary.cmake`  
  Automated boundary and bridge tests.
- `/Users/qing/Desktop/sources/gitee/NearCast/docs/superpowers/specs/2026-07-04-nearcast-axent-real-hid-media-replacement-design.md`  
  Keep as design reference; do not rewrite unless implementation reveals a real design correction.
- `/Users/qing/Desktop/sources/gitee/NearCast/docs/hardware/axent-hid-media-smoke-2026-07-04.md`  
  Add hardware smoke record during final validation.

---

### Task 1: Runtime Single-Session Stream Callback

**Repository:** `/Users/qing/Desktop/sources/gitee/Axent/third_party/axtp-cpp-runtime`

**Files:**
- Modify: `include/sdk/axtp_client.hpp`
- Modify: `tests/sdk/sdk_smoke_test.cpp`

- [ ] **Step 1: Check out the runtime branch**

```bash
cd /Users/qing/Desktop/sources/gitee/Axent/third_party/axtp-cpp-runtime
git switch codex/clean-runtime-boundaries
git status --short --branch
```

Expected: branch is `codex/clean-runtime-boundaries` and there are no unexpected tracked modifications.

- [ ] **Step 2: Add the failing SDK stream callback test**

Add this helper to the anonymous namespace in `/Users/qing/Desktop/sources/gitee/Axent/third_party/axtp-cpp-runtime/tests/sdk/sdk_smoke_test.cpp`:

```cpp
axtp::Bytes encodeStream(axtp::StreamPayload payload) {
    CapturingByteWriter writer;
    axtp::OutboundProcessor outbound(writer);
    outbound.sendStream(std::move(payload));
    return writer.bytes;
}
```

Append this test block near the end of `main()`, before `return 0;`:

```cpp
{
    axtp::sdk::AxtpClient client;
    std::vector<axtp::StreamPayload> received;
    client.setStreamHandler([&received](const axtp::BrokerContext&, const axtp::StreamPayload& stream) {
        received.push_back(stream);
    });

    auto transport = std::make_unique<axtp::MockTransport>();
    auto* rawTransport = transport.get();
    client.attachTransport(std::move(transport));

    axtp::StreamPayload stream;
    stream.streamId = 0x1001;
    stream.seqId = 7;
    stream.cursor = 123456;
    stream.data = {0x00, 0x00, 0x01, 0x65};
    rawTransport->injectIncoming(encodeStream(stream));

    client.poll();

    assert(received.size() == 1);
    assert(received.front().streamId == 0x1001);
    assert(received.front().seqId == 7);
    assert(received.front().cursor == 123456);
    assert(received.front().data.size() == 4);
}
```

- [ ] **Step 3: Run the test and verify it fails**

```bash
cmake -S . -B build -DAXTP_CPP_RUNTIME_BUILD_TESTS=ON
cmake --build build --target sdk_smoke_test
ctest --test-dir build -R sdk_smoke_test --output-on-failure
```

Expected: compile fails because `axtp::sdk::AxtpClient` has no `setStreamHandler` member.

- [ ] **Step 4: Add the minimal callback API**

In `/Users/qing/Desktop/sources/gitee/Axent/third_party/axtp-cpp-runtime/include/sdk/axtp_client.hpp`, add this public method near `registerEventHandler`:

```cpp
void setStreamHandler(BasicBroker<>::StreamHandler handler) {
    _broker.registerStreamHandler(std::move(handler));
}
```

Ensure `<utility>` is already included; it is currently present in this header.

- [ ] **Step 5: Run runtime tests**

```bash
cmake -S . -B build -DAXTP_CPP_RUNTIME_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
git diff --check
```

Expected: all runtime tests pass, and `git diff --check` has no output.

- [ ] **Step 6: Commit runtime callback**

```bash
git add include/sdk/axtp_client.hpp tests/sdk/sdk_smoke_test.cpp
git commit -m "feat: expose sdk stream callback"
```

---

### Task 2: Axent Adapter Media Frame Translation

**Repository:** `/Users/qing/Desktop/sources/gitee/Axent`

**Files:**
- Modify: `include/axent/adapters/axtp_adapter.hpp`
- Modify: `src/adapters/axtp_adapter.cpp`
- Modify: `tests/axtp_real_adapter_test.cpp`

- [ ] **Step 1: Create the Axent branch**

```bash
cd /Users/qing/Desktop/sources/gitee/Axent
git fetch origin
git switch main
git pull --ff-only
git switch -c codex/axent-hid-media-relay
git status --short --branch
```

Expected: branch is `codex/axent-hid-media-relay`; untracked legacy artifacts may remain untracked.

- [ ] **Step 2: Update Axent's runtime submodule pointer**

```bash
cd /Users/qing/Desktop/sources/gitee/Axent/third_party/axtp-cpp-runtime
git switch codex/clean-runtime-boundaries
git log --oneline -1
cd /Users/qing/Desktop/sources/gitee/Axent
git status --short third_party/axtp-cpp-runtime
```

Expected: parent Axent sees `third_party/axtp-cpp-runtime` modified to the Task 1 commit.

- [ ] **Step 3: Add failing adapter media translation coverage**

Extend `/Users/qing/Desktop/sources/gitee/Axent/tests/axtp_real_adapter_test.cpp` with a scripted transport test that:

```cpp
std::vector<axent::MediaFrame> frames;
axent::AxtpAdapterConfig config = axent::AxtpAdapter::na20_defaults();
axent::AxtpAdapter adapter(
    config,
    [&](const axtp::HidTransportOptions&) {
        auto transport = std::make_unique<ScriptedAxtpTransport>();
        scripted = transport.get();
        return transport;
    });

adapter.set_media_frame_callback([&frames](std::string device_id, axent::MediaFrame frame) {
    frame.device_id = std::move(device_id);
    frames.push_back(std::move(frame));
});

std::string error;
require(adapter.open_session_for_test("hid:0581:2581:NA20-SERIAL", error),
        "scripted adapter session should open");

scripted->injectStream(0x1001, 3, 777000, {0x00, 0x00, 0x01, 0x65});

require(frames.size() == 1, "stream payload should publish one media frame");
require(frames.front().device_id == "hid:0581:2581:NA20-SERIAL", "device id mismatch");
require(frames.front().stream_id == 0x1001, "stream id mismatch");
require(frames.front().kind == axent::MediaKind::Video, "stream kind mismatch");
require(frames.front().codec == axent::MediaCodec::H264, "codec mismatch");
require(frames.front().sequence_id == 3, "sequence mismatch");
require(frames.front().cursor == 777000, "cursor mismatch");
require(frames.front().timestamp_us == 777000, "timestamp mismatch");
require(axent::has_flag(frames.front().flags, axent::MediaFrameFlag::EndOfFrame),
        "end-of-frame flag missing");
```

Add `device_id` to `axent::MediaFrame` in this test only after Step 5 defines it. The initial compile failure is expected.

- [ ] **Step 4: Run the adapter test and verify it fails**

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target axtp_real_adapter_test
ctest --test-dir build -R axtp_real_adapter_test --output-on-failure
```

Expected: compile fails because `set_media_frame_callback`, `open_session_for_test`, or `MediaFrame::device_id` do not exist.

- [ ] **Step 5: Add the adapter media API**

Modify `/Users/qing/Desktop/sources/gitee/Axent/include/axent/media/media_frame.hpp`:

```cpp
struct MediaFrame {
    std::string session_id;
    std::string device_id;
    std::uint32_t stream_id = 0;
    MediaKind kind = MediaKind::Unknown;
    MediaCodec codec = MediaCodec::Unknown;
    std::uint64_t sequence_id = 0;
    std::uint64_t cursor = 0;
    std::uint64_t timestamp_us = 0;
    MediaFrameFlag flags = MediaFrameFlag::None;
    Bytes payload;
};
```

Modify `/Users/qing/Desktop/sources/gitee/Axent/include/axent/adapters/axtp_adapter.hpp`:

```cpp
using MediaFrameCallback = std::function<void(std::string device_id, MediaFrame frame)>;

void set_media_frame_callback(MediaFrameCallback callback);
bool open_session_for_test(const std::string& device_id, std::string& error);
```

Add private helpers:

```cpp
void handle_stream_payload_locked(const std::string& device_id, const axtp::BrokerContext& context, const axtp::StreamPayload& stream);
MediaFrame frame_from_stream_locked(const std::string& device_id, const axtp::StreamPayload& stream) const;

MediaFrameCallback media_frame_callback_;
```

- [ ] **Step 6: Implement stream-to-frame translation**

In `/Users/qing/Desktop/sources/gitee/Axent/src/adapters/axtp_adapter.cpp`, after creating `client_`, register the runtime callback:

```cpp
client->setStreamHandler([this, device_id](const axtp::BrokerContext& context, const axtp::StreamPayload& stream) {
    std::lock_guard<std::mutex> lock(mutex_);
    handle_stream_payload_locked(device_id, context, stream);
});
```

Implement conservative mapping:

```cpp
void AxtpAdapter::set_media_frame_callback(MediaFrameCallback callback)
{
    std::lock_guard<std::mutex> lock(mutex_);
    media_frame_callback_ = std::move(callback);
}

bool AxtpAdapter::open_session_for_test(const std::string& device_id, std::string& error)
{
    return ensure_session_locked(device_id, error);
}

MediaFrame AxtpAdapter::frame_from_stream_locked(const std::string& device_id, const axtp::StreamPayload& stream) const
{
    MediaFrame frame;
    frame.device_id = device_id;
    frame.stream_id = stream.streamId;
    frame.sequence_id = stream.seqId;
    frame.cursor = stream.cursor;
    frame.timestamp_us = stream.cursor;
    frame.payload = stream.data;
    frame.flags = MediaFrameFlag::EndOfFrame;
    if ((stream.streamId & 0xF000U) == 0x1000U) {
        frame.kind = MediaKind::Video;
        frame.codec = MediaCodec::H264;
    } else if ((stream.streamId & 0xF000U) == 0x2000U) {
        frame.kind = MediaKind::Audio;
        frame.codec = MediaCodec::Aac;
    } else {
        frame.kind = MediaKind::Unknown;
        frame.codec = MediaCodec::Opaque;
    }
    return frame;
}

void AxtpAdapter::handle_stream_payload_locked(const std::string& device_id,
                                               const axtp::BrokerContext&,
                                               const axtp::StreamPayload& stream)
{
    auto frame = frame_from_stream_locked(device_id, stream);
    if (media_frame_callback_) {
        auto callback = media_frame_callback_;
        callback(device_id, std::move(frame));
    }
}
```

Use the stream-id convention above for this task. Do not introduce runtime media-registry ownership into Axent in this task.

- [ ] **Step 7: Run Axent adapter tests**

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target axtp_real_adapter_test transport_media_types_test
ctest --test-dir build -R "axtp_real_adapter_test|transport_media_types_test" --output-on-failure
git diff --check
```

Expected: selected tests pass; no whitespace errors.

- [ ] **Step 8: Commit Axent adapter media translation**

```bash
git add include/axent/media/media_frame.hpp include/axent/adapters/axtp_adapter.hpp src/adapters/axtp_adapter.cpp tests/axtp_real_adapter_test.cpp third_party/axtp-cpp-runtime
git commit -m "feat: publish axtp stream media frames"
```

---

### Task 3: AxentHost Publishes Real Adapter Frames Into Media Relays

**Repository:** `/Users/qing/Desktop/sources/gitee/Axent`

**Files:**
- Modify: `include/axent/host/axent_host.hpp`
- Modify: `src/host/axent_host.cpp`
- Modify: `tests/axent_host_test.cpp`

- [ ] **Step 1: Add failing host relay test**

In `/Users/qing/Desktop/sources/gitee/Axent/tests/axent_host_test.cpp`, extend the scripted AXTP host section:

```cpp
real_request.media = true;
const auto media_lease = real_host.acquire_session(real_request);
require(media_lease.acquired, "real AXTP media lease should be acquired");

axent::MediaRelayOptions relay_options;
relay_options.max_frames = 4;
auto real_consumer = real_host.create_media_consumer(media_lease.session_id, relay_options);
require(real_consumer != nullptr, "real media consumer should be created");

scripted->injectStream(0x1001, 9, 9000, {0x00, 0x00, 0x01, 0x65});

const auto media_frame = real_consumer->read();
require(media_frame.has_value(), "real adapter stream should reach host media relay");
require(media_frame->session_id == media_lease.session_id, "media relay session mismatch");
require(media_frame->device_id == real_device.id, "media relay device mismatch");
require(media_frame->stream_id == 0x1001, "media relay stream mismatch");
require(media_frame->codec == axent::MediaCodec::H264, "media relay codec mismatch");
```

Expected initial failure: frames are not routed from adapter callback to host relay.

- [ ] **Step 2: Run the host test and verify it fails**

```bash
cmake --build build --target axent_host_test
ctest --test-dir build -R axent_host_test --output-on-failure
```

Expected: fails on missing media frame.

- [ ] **Step 3: Bind adapter callback after adapter creation**

In `/Users/qing/Desktop/sources/gitee/Axent/src/host/axent_host.cpp`, after `impl_->axtp_adapter` is created, downcast safely:

```cpp
if (auto* axtp_adapter = dynamic_cast<AxtpAdapter*>(impl_->axtp_adapter.get())) {
    axtp_adapter->set_media_frame_callback([this](std::string device_id, MediaFrame frame) {
        this->publish_media_frame_for_device(std::move(device_id), std::move(frame));
    });
}
```

Add public or private host method declaration in `/Users/qing/Desktop/sources/gitee/Axent/include/axent/host/axent_host.hpp`:

```cpp
bool publish_media_frame_for_device(std::string device_id, MediaFrame frame);
```

Implement it in `/Users/qing/Desktop/sources/gitee/Axent/src/host/axent_host.cpp`:

```cpp
bool AxentHost::publish_media_frame_for_device(std::string device_id, MediaFrame frame)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto owner = impl_->media_owner_session_by_device.find(device_id);
    if (owner == impl_->media_owner_session_by_device.end()) {
        return false;
    }
    const auto lease = impl_->lease_for_session_locked(owner->second);
    if (!lease.has_value() || !lease->media) {
        return false;
    }
    const auto relay = impl_->relays.find(owner->second);
    if (relay == impl_->relays.end() || !relay->second) {
        return false;
    }
    frame.session_id = owner->second;
    frame.device_id = std::move(device_id);
    relay->second->publish(std::move(frame));
    return true;
}
```

Keep `publish_media_frame(session_id, frame)` for tests and non-adapter publishers.

- [ ] **Step 4: Run Axent host and full tests**

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
git diff --check
```

Expected: all Axent tests pass.

- [ ] **Step 5: Commit AxentHost relay integration**

```bash
git add include/axent/host/axent_host.hpp src/host/axent_host.cpp tests/axent_host_test.cpp
git commit -m "feat: route axtp media frames through axent host"
```

---

### Task 4: NearCast Updates Axent Submodule and Bridge Metadata

**Repository:** `/Users/qing/Desktop/sources/gitee/NearCast`

**Files:**
- Modify: `third_party/axent`
- Modify: `src/sources/AxentMediaBridge.h`
- Modify: `src/sources/AxentMediaBridge.cpp`
- Modify: `tests/axent_media_bridge_test.cpp`

- [ ] **Step 1: Update NearCast's Axent submodule pointer**

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast/third_party/axent
git fetch /Users/qing/Desktop/sources/gitee/Axent codex/axent-hid-media-relay
git checkout FETCH_HEAD
git rev-parse --short HEAD
```

Then verify from NearCast:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
git diff --submodule=log -- third_party/axent
```

Expected: submodule points at the Axent commit containing Task 3.

- [ ] **Step 2: Add failing bridge metadata test**

Extend `/Users/qing/Desktop/sources/gitee/NearCast/tests/axent_media_bridge_test.cpp`:

```cpp
auto flagged = makeFrame(axent::MediaKind::Video, axent::MediaCodec::H264, 4097);
flagged.device_id = "hid:0581:2581:NA20-SERIAL";
flagged.session_id = "device-session-1";
flagged.timestamp_us = 555000;
flagged.flags = axent::MediaFrameFlag::KeyFrame | axent::MediaFrameFlag::EndOfFrame;

const auto converted = bridge.Convert(flagged);
if (!converted) {
    return fail("flagged H264 video should convert");
}
if (converted->deviceId != "hid:0581:2581:NA20-SERIAL") {
    return fail("device id should be preserved");
}
if (converted->sessionId != "device-session-1") {
    return fail("session id should be preserved");
}
if (converted->timestampUs != 555000) {
    return fail("timestamp should be preserved");
}
if (!converted->keyFrame || !converted->endOfFrame) {
    return fail("keyframe and end-of-frame flags should be preserved");
}
```

- [ ] **Step 3: Run the bridge test and verify it fails**

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target AxentMediaBridgeTest
ctest --test-dir build -R AxentMediaBridgeTest --output-on-failure
```

Expected: compile fails because `AxentMediaPayload` does not yet expose metadata fields.

- [ ] **Step 4: Extend bridge payload metadata**

Modify `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/AxentMediaBridge.h`:

```cpp
struct AxentMediaPayload {
    axtp::mediahost::MediaKind kind = axtp::mediahost::MediaKind::Video;
    axtp::StreamPayload stream;
    std::string deviceId;
    std::string sessionId;
    std::uint64_t timestampUs = 0;
    bool keyFrame = false;
    bool config = false;
    bool discontinuity = false;
    bool endOfFrame = false;
};
```

Include `<string>`.

Modify `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/AxentMediaBridge.cpp` after stream conversion:

```cpp
payload.deviceId = frame.device_id;
payload.sessionId = frame.session_id;
payload.timestampUs = frame.timestamp_us;
payload.keyFrame = axent::has_flag(frame.flags, axent::MediaFrameFlag::KeyFrame);
payload.config = axent::has_flag(frame.flags, axent::MediaFrameFlag::Config);
payload.discontinuity = axent::has_flag(frame.flags, axent::MediaFrameFlag::Discontinuity);
payload.endOfFrame = axent::has_flag(frame.flags, axent::MediaFrameFlag::EndOfFrame);
```

- [ ] **Step 5: Run bridge test**

```bash
cmake --build build --target AxentMediaBridgeTest
ctest --test-dir build -R AxentMediaBridgeTest --output-on-failure
git diff --check
```

Expected: bridge test passes; no whitespace errors.

- [ ] **Step 6: Commit bridge metadata and submodule update**

```bash
git add third_party/axent src/sources/AxentMediaBridge.h src/sources/AxentMediaBridge.cpp tests/axent_media_bridge_test.cpp
git commit -m "feat: update axent media bridge metadata"
```

---

### Task 5: NearCast Embedded Axent Source Feeds MediaCore

**Repository:** `/Users/qing/Desktop/sources/gitee/NearCast`

**Files:**
- Modify: `src/sources/EmbeddedAxentSource.h`
- Modify: `src/sources/EmbeddedAxentSource.cpp`
- Modify: `tests/embedded_axent_source_test.cpp`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Add a test sink hook for source media delivery**

In `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/EmbeddedAxentSource.h`, add a test-visible frame sink setter:

```cpp
using MediaPayloadSink = std::function<void(const AxentMediaPayload&)>;
void SetMediaPayloadSinkForTest(MediaPayloadSink sink);
```

Add includes for `<functional>`.

Add private members:

```cpp
void MediaLoop();
void StopMediaLoopLocked();
bool StartMediaCoreLocked(const HidAppOptions& options);
void PushMediaPayload(const AxentMediaPayload& payload);

std::unique_ptr<MediaCore> mediaCore_;
std::unique_ptr<axent::MediaConsumer> mediaConsumer_;
std::thread mediaThread_;
MediaPayloadSink mediaPayloadSink_;
std::uint64_t consumedFrames_ = 0;
```

Include `<thread>`, `<memory>`, and `"media/MediaCore.h"`.

- [ ] **Step 2: Add failing embedded source media test**

Extend `/Users/qing/Desktop/sources/gitee/NearCast/tests/embedded_axent_source_test.cpp`:

```cpp
std::vector<nearcast::sources::AxentMediaPayload> payloads;
source.SetMediaPayloadSinkForTest([&payloads](const nearcast::sources::AxentMediaPayload& payload) {
    payloads.push_back(payload);
});

if (!source.InjectMediaFrameForTest(makeAxentFrame(0x1001, 1, 1000))) {
    return fail("test media injection should publish");
}
source.WaitForConsumedFramesForTest(1, std::chrono::milliseconds(1000));
if (payloads.size() != 1) {
    return fail("embedded source should deliver one converted payload");
}
if (payloads.front().kind != axtp::mediahost::MediaKind::Video) {
    return fail("embedded source should deliver video payload");
}
```

Add test-only helper declarations to the header:

```cpp
bool InjectMediaFrameForTest(axent::MediaFrame frame);
bool WaitForConsumedFramesForTest(std::uint64_t minimum, std::chrono::milliseconds timeout);
```

Include `<chrono>` in the header. The initial compile failure is expected.

- [ ] **Step 3: Run the embedded source test and verify it fails**

```bash
cmake --build build --target EmbeddedAxentSourceTest
ctest --test-dir build -R EmbeddedAxentSourceTest --output-on-failure
```

Expected: compile fails because the test-only methods and media loop do not exist.

- [ ] **Step 4: Start real Axent adapter and create consumer**

Modify `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/EmbeddedAxentSource.cpp` initialization:

```cpp
axent::AxentHostOptions hostOptions;
hostOptions.enable_mock_adapter = false;
hostOptions.enable_axtp_adapter = true;
hostOptions.axtp = axent::AxtpAdapter::na20_defaults();
```

After acquiring the media lease:

```cpp
axent::MediaRelayOptions relayOptions;
relayOptions.max_frames = 64;
mediaConsumer_ = host_.create_media_consumer(lease_.session_id, relayOptions);
if (!mediaConsumer_) {
    host_.release_session(lease_.session_id, "media consumer unavailable");
    lease_ = {};
    host_.stop();
    stopping_ = true;
    return E_FAIL;
}
mediaThread_ = std::thread([this]() { MediaLoop(); });
```

For tests that run without hardware, keep a test factory path by adding a constructor overload:

```cpp
explicit EmbeddedAxentSource(axent::AxentHostOptions options);
```

Store it in `std::optional<axent::AxentHostOptions> hostOptionsOverride_;`, and use it instead of defaults when present.

- [ ] **Step 5: Implement media loop and test helpers**

In `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/EmbeddedAxentSource.cpp`:

```cpp
void EmbeddedAxentSource::MediaLoop()
{
    for (;;) {
        axent::MediaConsumer* consumer = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || !mediaConsumer_) {
                break;
            }
            consumer = mediaConsumer_.get();
        }

        auto frame = consumer->read();
        if (!frame.has_value()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        auto payload = bridge_.Convert(*frame);
        if (!payload.has_value()) {
            continue;
        }
        PushMediaPayload(*payload);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++consumedFrames_;
        }
        cv_.notify_all();
    }
}

void EmbeddedAxentSource::StopMediaLoopLocked()
{
    if (mediaConsumer_) {
        mediaConsumer_.reset();
    }
}
```

In `Shutdown()`, set `stopping_ = true`, release the Axent session so the relay closes, reset `mediaConsumer_` under the lock, then join outside the lock:

```cpp
if (mediaThread_.joinable()) {
    mediaThread_.join();
}
```

Implement test helpers:

```cpp
void EmbeddedAxentSource::SetMediaPayloadSinkForTest(MediaPayloadSink sink)
{
    std::lock_guard<std::mutex> lock(mutex_);
    mediaPayloadSink_ = std::move(sink);
}

bool EmbeddedAxentSource::InjectMediaFrameForTest(axent::MediaFrame frame)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (!LeaseAcquired(lease_)) {
        return false;
    }
    return host_.publish_media_frame(lease_.session_id, std::move(frame));
}

bool EmbeddedAxentSource::WaitForConsumedFramesForTest(std::uint64_t minimum,
                                                       std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, timeout, [this, minimum]() {
        return consumedFrames_ >= minimum || stopping_;
    });
}
```

Add this production sink path:

```cpp
void EmbeddedAxentSource::PushMediaPayload(const AxentMediaPayload& payload)
{
    MediaPayloadSink testSink;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        testSink = mediaPayloadSink_;
    }
    if (mediaCore_) {
        mediaCore_->pushFrame(payload.kind, payload.stream);
    }
    if (testSink) {
        testSink(payload);
    }
}
```

Replace the direct test sink call in `MediaLoop()` with:

```cpp
PushMediaPayload(*payload);
```

Add minimal `MediaCore` lifecycle wiring in `Initialize()`:

```cpp
if (!mediaCore_) {
    mediaCore_ = std::make_unique<MediaCore>();
}
mediaCore_->setRendererAutoStartEnabled(true);
nearcast::media::MediaRenderHostOptions renderOptions;
renderOptions.backend = nearcast::media::RenderBackend::MfD3d11;
renderOptions.h264FeedMode = options.h264FeedMode == HidH264FeedMode::AnnexBAccessUnit
                                  ? nearcast::media::H264FeedMode::AnnexBAccessUnit
                                  : nearcast::media::H264FeedMode::StreamChunk;
renderOptions.enableVideo = options.enableVideo;
renderOptions.enableAudio = options.enableAudio;
renderOptions.startMuted = options.startMuted;
renderOptions.overlayEnabled = options.enableOverlay;
renderOptions.overlayMode = options.debugUi ? nearcast::media::OverlayMode::Debug
                                            : nearcast::media::OverlayMode::Product;
renderOptions.lazyVideoWindow = !options.debugUi;
renderOptions.showStatsOverlay = true;
renderOptions.showIdleStatusScreen = options.debugUi;
renderOptions.startFullscreen = !options.debugUi;
renderOptions.deferShowUntilFirstPresent = !options.debugUi;
renderOptions.muteOnStreamOpen = true;
renderOptions.allowSurfaceDoubleClickFullscreen = options.debugUi;
renderOptions.traceMediaFrames = options.debugUi;
renderOptions.maxVideoPresentFps = options.renderFpsCap;

MediaCoreOptions coreOptions;
coreOptions.maxVideoFrames = options.maxVideoFrames;
coreOptions.flowMode = options.flowMode == HidFlowMode::Realtime
                           ? MediaCoreFlowMode::Realtime
                           : (options.flowMode == HidFlowMode::Off ? MediaCoreFlowMode::Off
                                                                    : MediaCoreFlowMode::Conservative);
coreOptions.maxQueueLatencyMs = options.maxQueueLatencyMs;
coreOptions.catchUpRecoveryBufferMs = options.catchUpRecoveryBufferMs;
if (startMediaCore_ && !mediaCore_->start(renderOptions, coreOptions)) {
    host_.release_session(lease_.session_id, "media core start failed");
    lease_ = {};
    host_.stop();
    stopping_ = true;
    return E_FAIL;
}
if (startMediaCore_) {
    mediaCore_->setStatusText("Axent HID receiver starting...");
}
```

Guard renderer startup in tests with:

```cpp
bool startMediaCore_ = true;
void DisableMediaCoreForTest();
```

Production `EmbeddedAxentSource` must leave `startMediaCore_` enabled. `EmbeddedAxentSourceTest` may call `DisableMediaCoreForTest()` before `Initialize()` so the test validates the source-to-bridge loop without creating a renderer.

In `Shutdown()`, stop media first:

```cpp
if (mediaCore_) {
    mediaCore_->stop();
    mediaCore_.reset();
}
```

- [ ] **Step 6: Run embedded source test**

Update `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt` so `EmbeddedAxentSourceTest` compiles the same media implementation used by production:

```cmake
add_executable(EmbeddedAxentSourceTest
    tests/embedded_axent_source_test.cpp
    src/sources/EmbeddedAxentSource.cpp
    src/sources/AxentMediaBridge.cpp
    src/media/MediaCore.cpp
    src/media/render/win32/MediaRenderHost.cpp
)
```

Keep the existing Windows compile definitions and add the same Windows media libraries used by `nearcast` if the linker requires them:

```cmake
target_link_libraries(EmbeddedAxentSourceTest PRIVATE
    axent::libaxent
    axtp_media_profile
    mfplat
    mf
    mfreadwrite
    mfuuid
    wmcodecdspuuid
    d3d11
    dxgi
    user32
    gdi32
    gdiplus
    ole32
    oleaut32
    uuid
    avrt
    advapi32
    mmdevapi
    propsys
    shell32
)
```

```bash
cmake --build build --target EmbeddedAxentSourceTest
ctest --test-dir build -R EmbeddedAxentSourceTest --output-on-failure
git diff --check
```

Expected: embedded source test passes and confirms converted frames flow through the source.

- [ ] **Step 7: Commit embedded source media delivery**

```bash
git add CMakeLists.txt src/sources/EmbeddedAxentSource.h src/sources/EmbeddedAxentSource.cpp tests/embedded_axent_source_test.cpp
git commit -m "feat: feed nearcast media from axent source"
```

---

### Task 6: NearCast Removes Legacy HID From Production Target

**Repository:** `/Users/qing/Desktop/sources/gitee/NearCast`

**Files:**
- Modify: `CMakeLists.txt`
- Modify: `src/App.h`
- Modify: `src/App.cpp`
- Modify: `src/main.cpp`
- Modify: `tests/source_contract_compile_test.cpp`
- Create: `tests/cmake/verify_axent_hid_boundary.cmake`

- [ ] **Step 1: Add failing dependency boundary script**

Create `/Users/qing/Desktop/sources/gitee/NearCast/tests/cmake/verify_axent_hid_boundary.cmake`:

```cmake
cmake_minimum_required(VERSION 3.21)

if(NOT DEFINED NEARCAST_REPO_ROOT)
    message(FATAL_ERROR "NEARCAST_REPO_ROOT is required")
endif()

file(READ "${NEARCAST_REPO_ROOT}/CMakeLists.txt" NEARCAST_CMAKE)

string(REGEX MATCH "add_executable\\(nearcast[^\\)]*src/hid/HidAxtpRuntimeHost\\.cpp" LEGACY_IN_TARGET "${NEARCAST_CMAKE}")
if(LEGACY_IN_TARGET)
    message(FATAL_ERROR "nearcast target must not compile HidAxtpRuntimeHost.cpp")
endif()

string(REGEX MATCH "target_link_libraries\\(nearcast[^\\)]*axtp_transport_hidapi" HID_LINK "${NEARCAST_CMAKE}")
if(HID_LINK)
    message(FATAL_ERROR "nearcast target must not link axtp_transport_hidapi directly")
endif()

string(REGEX MATCH "target_link_libraries\\(nearcast[^\\)]*axtp_transport_websocket_ix" WS_LINK "${NEARCAST_CMAKE}")
if(WS_LINK)
    message(FATAL_ERROR "nearcast target must not link axtp_transport_websocket_ix directly")
endif()

file(GLOB_RECURSE NEARCAST_SOURCE
    "${NEARCAST_REPO_ROOT}/src/*.cpp"
    "${NEARCAST_REPO_ROOT}/src/*.h")
foreach(path IN LISTS NEARCAST_SOURCE)
    if(path MATCHES "/src/hid/HidAxtpRuntimeHost\\.(cpp|h)$")
        continue()
    endif()
    file(READ "${path}" CONTENT)
    if(CONTENT MATCHES "transports/hidapi/hid_transport\\.hpp")
        message(FATAL_ERROR "production source includes concrete HID transport: ${path}")
    endif()
endforeach()
```

Register it in `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt`:

```cmake
add_test(
    NAME AxentHidBoundaryTest
    COMMAND ${CMAKE_COMMAND}
        -DNEARCAST_REPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/verify_axent_hid_boundary.cmake
)
```

- [ ] **Step 2: Run boundary test and verify it fails**

```bash
cmake -S . -B build -DBUILD_TESTING=ON
ctest --test-dir build -R AxentHidBoundaryTest --output-on-failure
```

Expected: fails because `nearcast` still compiles `HidAxtpRuntimeHost.cpp` and links concrete transport targets.

- [ ] **Step 3: Remove legacy HID from production target**

Modify `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt`:

- Remove `src/hid/HidAxtpRuntimeHost.cpp` from `add_executable(nearcast ...)`.
- Remove `axtp_transport_hidapi` from `target_link_libraries(nearcast PRIVATE ...)`.
- Remove `axtp_transport_websocket_ix` from `target_link_libraries(nearcast PRIVATE ...)`.
- Keep `axtp_sdk`, `axtp_json_rpc`, `axtp_stream`, and `axtp_media_profile` only if other production code still uses them.
- Keep `src/hid/HidAxtpRuntimeHost.*` files in the repository.

- [ ] **Step 4: Make Axent the default HID provider**

Modify `/Users/qing/Desktop/sources/gitee/NearCast/src/App.h`:

```cpp
enum class HidProviderMode {
    AxentEmbedded,
    LegacyUnavailable,
};

HidProviderMode provider = HidProviderMode::AxentEmbedded;
```

Modify `/Users/qing/Desktop/sources/gitee/NearCast/src/main.cpp` provider parsing:

```cpp
if (value == L"axent" || value == L"axent-embedded") {
    options.hid.provider = HidProviderMode::AxentEmbedded;
} else if (value == L"legacy") {
    Log::Write(L"--hid-provider legacy is unavailable in this build; using axent-embedded.");
    options.hid.provider = HidProviderMode::AxentEmbedded;
} else {
    Log::Write(L"Unknown --hid-provider value ignored: %s", value.c_str());
}
```

Modify `/Users/qing/Desktop/sources/gitee/NearCast/src/App.cpp`:

- Remove `#include "hid/HidAxtpRuntimeHost.h"`.
- Always construct `nearcast::sources::EmbeddedAxentSource` for HID.

```cpp
hidSource_ = std::make_unique<nearcast::sources::EmbeddedAxentSource>();
```

Keep the `NEARCAST_ENABLE_AXENT_EMBEDDED` compile guard only if it now fails configure when disabled:

```cpp
#if !defined(NEARCAST_ENABLE_AXENT_EMBEDDED)
#error "NearCast production HID requires NEARCAST_ENABLE_AXENT_EMBEDDED"
#endif
```

- [ ] **Step 5: Update source contract compile test**

Modify `/Users/qing/Desktop/sources/gitee/NearCast/tests/source_contract_compile_test.cpp`:

```cpp
#include <type_traits>

#include "sources/EmbeddedAxentSource.h"
#include "sources/NearCastSource.h"

int main()
{
    static_assert(std::is_base_of_v<nearcast::sources::INearCastSource,
                                    nearcast::sources::EmbeddedAxentSource>);
    static_assert(!std::is_abstract_v<nearcast::sources::EmbeddedAxentSource>);
    return 0;
}
```

- [ ] **Step 6: Run boundary and compile tests**

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --target SourceContractCompileTest EmbeddedAxentSourceTest AxentMediaBridgeTest
ctest --test-dir build -R "AxentHidBoundaryTest|SourceContractCompileTest|EmbeddedAxentSourceTest|AxentMediaBridgeTest" --output-on-failure
git diff --check
```

Expected: boundary and selected tests pass.

- [ ] **Step 7: Commit production target replacement**

```bash
git add CMakeLists.txt src/App.h src/App.cpp src/main.cpp tests/source_contract_compile_test.cpp tests/cmake/verify_axent_hid_boundary.cmake
git commit -m "feat: make axent the nearcast hid provider"
```

---

### Task 7: Local Full Verification

**Repository:** `/Users/qing/Desktop/sources/gitee/NearCast`

**Files:**
- Modify only if verification exposes a tracked issue.

- [ ] **Step 1: Verify Axent full test suite**

```bash
cd /Users/qing/Desktop/sources/gitee/Axent
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
git diff --check
git status --short --branch
```

Expected: Axent tests pass; only intentional committed branch changes exist.

- [ ] **Step 2: Verify Runtime full test suite**

```bash
cd /Users/qing/Desktop/sources/gitee/Axent/third_party/axtp-cpp-runtime
cmake -S . -B build -DAXTP_CPP_RUNTIME_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
git diff --check
git status --short --branch
```

Expected: runtime tests pass; branch is `codex/clean-runtime-boundaries`.

- [ ] **Step 3: Verify NearCast local tests**

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
git diff --check
git status --short --branch
```

Expected on a Windows-capable environment: configure, build, and tests pass. If macOS cannot build the Windows target, capture the exact configure/build blocker and still run any available CMake script tests that do not require the Windows toolchain.

- [ ] **Step 4: Commit verification doc update if local limitations exist**

If local macOS cannot build the Windows target, create `/Users/qing/Desktop/sources/gitee/NearCast/docs/hardware/local-verification-2026-07-04.md`:

```markdown
# Local Verification: Axent HID Media Replacement

Date: 2026-07-04

Local system:
- OS:
- Compiler/CMake:

Passed:
- Axent configure/build/CTest:
- Runtime configure/build/CTest:
- NearCast script or partial tests:

Blocked locally:
- NearCast Windows target:
- Exact blocker:

Required follow-up:
- Run Windows build and hardware smoke before merge.
```

Fill in the actual command outputs in prose. Then commit:

```bash
git add docs/hardware/local-verification-2026-07-04.md
git commit -m "docs: record local axent hid verification"
```

If local Windows-capable verification passes completely, skip this commit.

---

### Task 8: Hardware Smoke Record

**Repository:** `/Users/qing/Desktop/sources/gitee/NearCast`

**Files:**
- Create: `docs/hardware/axent-hid-media-smoke-2026-07-04.md`

- [ ] **Step 1: Run Windows hardware smoke**

On the Windows or hardware-connected machine:

```powershell
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --config Release --target nearcast
ctest --test-dir build -C Release --output-on-failure
.\build\Release\nearcast.exe --source hid --hid-provider axent-embedded --log --trace-media-frames
```

Expected:

- NearCast starts with provider `axent-embedded`.
- Axent discovers the AXTP HID device.
- Axent acquires a media lease.
- AXTP stream frames are logged as `axent::MediaFrame` or equivalent bridge counters.
- NearCast `MediaCore` input counters increase.
- Visible casting works, or media input statistics show steady video/audio payloads reaching `MediaCore`.

- [ ] **Step 2: Record hardware smoke evidence**

Create `/Users/qing/Desktop/sources/gitee/NearCast/docs/hardware/axent-hid-media-smoke-2026-07-04.md` and replace every bracketed value with real smoke data:

```markdown
# Axent HID Media Smoke

Date: 2026-07-04

System:
- OS: [real OS and version]
- Build config: [real build config]
- NearCast commit: [real NearCast commit SHA]
- Axent submodule commit: [real Axent commit SHA]
- Runtime submodule commit: [real runtime commit SHA]

Device:
- VID/PID: [real VID/PID]
- Serial/path: [real serial or HID path]
- Product: [real product string]

Command:
```powershell
.\build\Release\nearcast.exe --source hid --hid-provider axent-embedded --log --trace-media-frames
```

Observed:
- Device discovery: [log line or summary]
- Session/media lease: [log line or summary]
- First video frame: [log line or counter]
- First audio frame: [log line or counter]
- MediaCore input stats: [counter values]
- Visible casting result: [observed result]

Result: PASS
```
```

Fill all fields with real values. Do not mark `PASS` unless frames reached `MediaCore`.

- [ ] **Step 3: Commit hardware smoke record**

```bash
git add docs/hardware/axent-hid-media-smoke-2026-07-04.md
git commit -m "docs: record axent hid media smoke"
```

---

### Task 9: Final Boundary Review and Branch Handoff

**Repository:** `/Users/qing/Desktop/sources/gitee/NearCast`

**Files:**
- Modify only if review finds issues.

- [ ] **Step 1: Check dependency boundary**

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
rg -n "HidAxtpRuntimeHost|transports/hidapi/hid_transport.hpp|axtp_transport_hidapi|axtp_transport_websocket_ix" CMakeLists.txt src tests
ctest --test-dir build -R AxentHidBoundaryTest --output-on-failure
git diff --submodule=log -- third_party/axent
```

Expected:

- `HidAxtpRuntimeHost` appears only in legacy source files, docs, or rollback references.
- No production source includes `transports/hidapi/hid_transport.hpp`.
- `nearcast` does not directly link `axtp_transport_hidapi` or `axtp_transport_websocket_ix`.
- Axent submodule points to the Axent HID media relay commit.

- [ ] **Step 2: Check runtime boundary**

```bash
cd /Users/qing/Desktop/sources/gitee/Axent/third_party/axtp-cpp-runtime
ctest --test-dir build -R "boundary|sdk" --output-on-failure
rg -n "MultiSessionHost|AxentHost|NearCast|MediaCore|hidapi" include/sdk include/core include/stream include/profiles
```

Expected:

- Runtime boundary tests pass.
- No runtime SDK/core code references `AxentHost`, `NearCast`, or `MediaCore`.
- HID references remain limited to optional transport headers or tooling-compatible areas.

- [ ] **Step 3: Request code review**

Use `superpowers:requesting-code-review` for:

- Runtime Task 1 commit.
- Axent Task 2-3 commits.
- NearCast Task 4-8 commits.

Review focus:

- Real stream payloads cannot publish to the wrong device/session.
- `AxtpAdapter` callback does not deadlock with `AxentHost`.
- NearCast media loop shuts down without racing the host/consumer.
- Boundary script cannot be fooled by comments or unrelated targets.
- Hardware smoke evidence actually proves frames reached `MediaCore`.

- [ ] **Step 4: Finish branch**

After review issues are resolved and all verification is recorded, use `superpowers:finishing-a-development-branch`.

Expected handoff options:

- Push Axent branch and open PR.
- Push runtime branch if runtime changes are standalone.
- Push NearCast branch and open PR after submodule pins are reachable.

## Self-Review

Spec coverage:

- Repository and branch boundaries are covered in Ground Rules and Tasks 1-4.
- Axent-owned concrete transport and stream relay are covered in Tasks 2-3.
- Runtime clean boundary is covered in Tasks 1 and 9.
- NearCast default Axent provider and legacy target removal are covered in Tasks 5-6.
- Automated fixture tests are covered in Tasks 1-7.
- Hardware smoke record is covered in Task 8.
- Final dependency and review gates are covered in Task 9.

Placeholder scan:

- This plan intentionally contains no `TBD`, `TODO`, or open-ended "handle edge cases" steps.
- Hardware evidence fields are blanks to be filled with actual smoke results, not design placeholders; the task explicitly requires real values before commit.

Type consistency:

- Runtime exposes `AxtpClient::setStreamHandler(BasicBroker<>::StreamHandler)`.
- Axent adds `MediaFrame::device_id`, `AxtpAdapter::set_media_frame_callback`, and `AxentHost::publish_media_frame_for_device`.
- NearCast bridge consumes `axent::MediaFrame` and produces `AxentMediaPayload`.
