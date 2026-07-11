# NearCast Axent Phased Integration Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Integrate Axent into NearCast as a third-party library, add a NearCast source contract, and provide an optional embedded Axent mock provider without replacing the production HID/AXTP path.

**Architecture:** Treat the current NearCast AXTP dependency-boundary work as a prerequisite. Make Axent consumable by a parent CMake project with parent-provided AXTP runtime targets, then add `third_party/axent` to NearCast. Route the existing HID host through a NearCast source contract and add an optional Axent embedded provider that uses `axent::AxentHost` while leaving `HidAxtpRuntimeHost` as the production fallback.

**Tech Stack:** C++17, CMake, Windows/MSVC, `axtp-cpp-runtime`, `hidapi`, `IXWebSocket`, `axent::libaxent`, PowerShell validation scripts.

---

## Scope

This plan implements Phase 0, Phase 1, and the mock/provider part of Phase 2 from:

`/Users/qing/Desktop/sources/gitee/NearCast/docs/superpowers/specs/2026-07-03-nearcast-axent-phased-integration-design.md`

It does not replace the real HID/AXTP streaming path. Phase 3 requires Axent to implement a real HID/AXTP adapter first.

## Current Workspace Rules

- NearCast workspace: `/Users/qing/Desktop/sources/gitee/NearCast`
- Axent workspace: `/Users/qing/Desktop/sources/gitee/Axent`
- NearCast branch at plan time: `codex/nearcast-clean-axtp-runtime-deps`
- Axent branch at plan time: `codex/axent-nearcast-style-foundation`
- Current NearCast index already contains AXTP dependency-boundary prerequisite changes. Task 0 commits those changes before Axent integration tasks begin.
- Do not remove or downgrade `src/hid/HidAxtpRuntimeHost.*`.
- Do not make Axent the default production HID provider.

## File Structure

Axent prerequisite:

- Modify `/Users/qing/Desktop/sources/gitee/Axent/cmake/AxentDependencies.cmake`
  Adds parent-provided AXTP runtime mode.
- Modify `/Users/qing/Desktop/sources/gitee/Axent/CMakeLists.txt`
  Adds `AXENT_BUILD_TESTING` so parent projects can consume `libaxent` without importing Axent tests.
- Modify `/Users/qing/Desktop/sources/gitee/Axent/tests/cmake/verify_axent_dependency_boundary.cmake`
  Guards the new parent-consumption behavior.

NearCast third-party build proof:

- Modify `/Users/qing/Desktop/sources/gitee/NearCast/.gitmodules`
  Adds `third_party/axent`.
- Modify `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt`
  Adds Axent subdirectory using external runtime targets and an Axent build proof test.
- Modify `/Users/qing/Desktop/sources/gitee/NearCast/scripts/Test-AxtpDependencyBoundary.ps1`
  Verifies Axent is consumed with parent-provided runtime dependencies.
- Create `/Users/qing/Desktop/sources/gitee/NearCast/tests/axent_build_proof_test.cpp`
  Smoke test for `axent::AxentHost`.

NearCast source contract:

- Create `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/NearCastSource.h`
  Source-provider interface used by HID-compatible providers.
- Modify `/Users/qing/Desktop/sources/gitee/NearCast/src/hid/HidAxtpRuntimeHost.h`
  Makes the existing HID host implement the source contract.
- Modify `/Users/qing/Desktop/sources/gitee/NearCast/src/App.h`
  Stores the HID-compatible source behind the source contract.
- Modify `/Users/qing/Desktop/sources/gitee/NearCast/src/App.cpp`
  Replaces direct `hidHost_` usage with the source contract.
- Create `/Users/qing/Desktop/sources/gitee/NearCast/tests/source_contract_compile_test.cpp`
  Compile-time guard that the legacy HID host implements the contract.

Embedded Axent source:

- Create `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/AxentMediaBridge.h`
  Converts Axent media frames into NearCast media payloads and tracks conversion diagnostics.
- Create `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/AxentMediaBridge.cpp`
  Implements conversion rules.
- Create `/Users/qing/Desktop/sources/gitee/NearCast/tests/axent_media_bridge_test.cpp`
  Covers video/audio mapping and unsupported codec drops.
- Create `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/EmbeddedAxentSource.h`
  Optional Axent-backed source provider.
- Create `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/EmbeddedAxentSource.cpp`
  Uses `axent::AxentHost` with mock adapter/session/media lease.
- Create `/Users/qing/Desktop/sources/gitee/NearCast/tests/embedded_axent_source_test.cpp`
  Verifies lifecycle, status, flow snapshot, and stop semantics.
- Modify `/Users/qing/Desktop/sources/gitee/NearCast/src/App.h`
  Adds `HidProviderMode`.
- Modify `/Users/qing/Desktop/sources/gitee/NearCast/src/main.cpp`
  Parses `--hid-provider legacy|axent-embedded`.
- Modify `/Users/qing/Desktop/sources/gitee/NearCast/README.md`
  Documents the optional provider and replacement boundary.

---

### Task 0: Commit NearCast AXTP Dependency Boundary Prerequisite

**Files:**
- Existing staged: `/Users/qing/Desktop/sources/gitee/NearCast/.github/workflows/windows-build.yml`
- Existing staged: `/Users/qing/Desktop/sources/gitee/NearCast/.github/workflows/windows-release.yml`
- Existing staged: `/Users/qing/Desktop/sources/gitee/NearCast/.gitmodules`
- Existing staged: `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt`
- Existing staged: `/Users/qing/Desktop/sources/gitee/NearCast/README.md`
- Existing staged: `/Users/qing/Desktop/sources/gitee/NearCast/docs/HID_TRANSPORT_RENDERING_CAPABILITIES.md`
- Existing staged: `/Users/qing/Desktop/sources/gitee/NearCast/scripts/Test-AxtpDependencyBoundary.ps1`
- Existing staged: `/Users/qing/Desktop/sources/gitee/NearCast/third_party/IXWebSocket`
- Existing staged: `/Users/qing/Desktop/sources/gitee/NearCast/third_party/axtp-cpp-runtime`
- Existing staged: `/Users/qing/Desktop/sources/gitee/NearCast/third_party/hidapi`

- [ ] **Step 1: Verify only the prerequisite files are staged**

Run:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
git diff --cached --name-only
```

Expected staged paths:

```text
.github/workflows/windows-build.yml
.github/workflows/windows-release.yml
.gitmodules
CMakeLists.txt
README.md
docs/HID_TRANSPORT_RENDERING_CAPABILITIES.md
scripts/Test-AxtpDependencyBoundary.ps1
third_party/IXWebSocket
third_party/axtp-cpp-runtime
third_party/hidapi
```

- [ ] **Step 2: Run text-level dependency-boundary checks**

Run on Windows PowerShell:

```powershell
Set-Location -LiteralPath (git rev-parse --show-toplevel)
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Test-AxtpDependencyBoundary.ps1
```

Expected output:

```text
AXTP dependency boundary check passed.
```

If executing from macOS before Windows verification, run the non-Windows checks:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
git diff --check
git diff --cached --check
```

Expected: no output.

- [ ] **Step 3: Commit the prerequisite**

Run:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
git commit -m "build: clean nearcast axtp runtime dependencies"
```

Expected: a commit containing only the staged prerequisite files.

---

### Task 1: Make Axent Consumable By Parent CMake Projects

**Files:**
- Modify: `/Users/qing/Desktop/sources/gitee/Axent/cmake/AxentDependencies.cmake`
- Modify: `/Users/qing/Desktop/sources/gitee/Axent/CMakeLists.txt`
- Modify: `/Users/qing/Desktop/sources/gitee/Axent/tests/cmake/verify_axent_dependency_boundary.cmake`

- [ ] **Step 1: Add a failing dependency-boundary assertion**

Modify `/Users/qing/Desktop/sources/gitee/Axent/tests/cmake/verify_axent_dependency_boundary.cmake` by adding these assertions near the existing dependency-boundary checks:

```cmake
assert_file_contains(
    "${AXENT_REPO_ROOT}/cmake/AxentDependencies.cmake"
    "AXENT_USE_EXTERNAL_AXTP_RUNTIME"
    "Axent must expose a parent-provided AXTP runtime option"
)

assert_file_contains(
    "${AXENT_REPO_ROOT}/cmake/AxentDependencies.cmake"
    "axtp::runtime"
    "Axent external runtime mode must validate axtp::runtime"
)

assert_file_contains(
    "${AXENT_REPO_ROOT}/CMakeLists.txt"
    "AXENT_BUILD_TESTING"
    "Axent must allow parent projects to disable Axent tests"
)
```

- [ ] **Step 2: Run the test and verify it fails**

Run:

```bash
cd /Users/qing/Desktop/sources/gitee/Axent
cmake -S . -B build -DBUILD_TESTING=ON
ctest --test-dir build -R axent_dependency_boundary --output-on-failure
```

Expected: `axent_dependency_boundary` fails because `AXENT_USE_EXTERNAL_AXTP_RUNTIME` and `AXENT_BUILD_TESTING` are not present.

- [ ] **Step 3: Implement parent-provided AXTP runtime mode**

In `/Users/qing/Desktop/sources/gitee/Axent/cmake/AxentDependencies.cmake`, replace the initial variable block and the unconditional runtime `add_subdirectory` block with this structure:

```cmake
set(AXENT_THIRD_PARTY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party" CACHE PATH "Axent third-party dependency root")

set(AXENT_BUILD_CONCRETE_TRANSPORT_DEPS ON CACHE BOOL "Build Axent-owned concrete transport dependencies")
set(AXENT_USE_EXTERNAL_AXTP_RUNTIME OFF CACHE BOOL "Use AXTP runtime targets already provided by a parent project")

function(axent_require_target target_name message_text)
    if(NOT TARGET ${target_name})
        message(FATAL_ERROR "${message_text}")
    endif()
endfunction()
```

Keep the existing `axent_select_hidapi_target`, save/restore helpers, and concrete transport dependency block.

Replace the unconditional AXTP runtime section with:

```cmake
if(AXENT_USE_EXTERNAL_AXTP_RUNTIME)
    axent_require_target(axtp::core "AXENT_USE_EXTERNAL_AXTP_RUNTIME requires axtp::core")
    axent_require_target(axtp::json_rpc "AXENT_USE_EXTERNAL_AXTP_RUNTIME requires axtp::json_rpc")
    axent_require_target(axtp::runtime "AXENT_USE_EXTERNAL_AXTP_RUNTIME requires axtp::runtime")
    axent_require_target(axtp::sdk "AXENT_USE_EXTERNAL_AXTP_RUNTIME requires axtp::sdk")
else()
    set(AXTP_CPP_RUNTIME_BUILD_SDK ON CACHE BOOL "" FORCE)
    set(AXTP_CPP_RUNTIME_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
    set(AXTP_CPP_RUNTIME_TOOLS_FETCH_DEPS OFF CACHE BOOL "" FORCE)
    set(AXTP_CPP_RUNTIME_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(AXTP_CPP_RUNTIME_BUILD_CONFORMANCE OFF CACHE BOOL "" FORCE)
    set(AXTP_CPP_RUNTIME_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    set(AXTP_BUILD_JSON_RPC ON CACHE BOOL "" FORCE)
    set(AXTP_BUILD_OPTIONAL_TRANSPORTS ON CACHE BOOL "" FORCE)

    if(EXISTS "${AXENT_THIRD_PARTY_DIR}/axtp-cpp-runtime/CMakeLists.txt")
        add_subdirectory("${AXENT_THIRD_PARTY_DIR}/axtp-cpp-runtime" "${CMAKE_CURRENT_BINARY_DIR}/third_party/axtp-cpp-runtime")
    else()
        message(FATAL_ERROR "Missing third_party/axtp-cpp-runtime. Run git submodule update --init --recursive.")
    endif()

    if(AXTP_CPP_RUNTIME_BUILD_TOOLS OR AXTP_CPP_RUNTIME_TOOLS_FETCH_DEPS)
        message(FATAL_ERROR "Axent owns concrete AXTP transport dependencies; do not enable cpp-runtime tool dependency fetching.")
    endif()
endif()
```

Keep the existing concrete dependency target guards after this block:

```cmake
if(AXENT_BUILD_CONCRETE_TRANSPORT_DEPS AND NOT TARGET ixwebsocket::ixwebsocket)
    message(FATAL_ERROR "Axent must provide ixwebsocket::ixwebsocket before adding axtp-cpp-runtime.")
endif()
if(AXENT_BUILD_CONCRETE_TRANSPORT_DEPS AND NOT TARGET hidapi::hidapi)
    message(FATAL_ERROR "Axent must provide hidapi::hidapi before adding axtp-cpp-runtime.")
endif()
```

- [ ] **Step 4: Add an Axent testing option**

In `/Users/qing/Desktop/sources/gitee/Axent/CMakeLists.txt`, after `include(CTest)`, add:

```cmake
option(AXENT_BUILD_TESTING "Build Axent test executables" ${BUILD_TESTING})
```

Then replace:

```cmake
if(BUILD_TESTING)
```

with:

```cmake
if(AXENT_BUILD_TESTING)
```

- [ ] **Step 5: Verify Axent still builds and tests standalone**

Run:

```bash
cd /Users/qing/Desktop/sources/gitee/Axent
cmake -S . -B build -DBUILD_TESTING=ON -DAXENT_BUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
git diff --check
```

Expected: configure succeeds, build succeeds, all Axent tests pass, and `git diff --check` has no output.

- [ ] **Step 6: Commit and push Axent prerequisite**

Run:

```bash
cd /Users/qing/Desktop/sources/gitee/Axent
git add CMakeLists.txt cmake/AxentDependencies.cmake tests/cmake/verify_axent_dependency_boundary.cmake
git commit -m "build: allow parent-provided axtp runtime"
git push -u origin codex/axent-nearcast-style-foundation
```

Expected: Axent branch `codex/axent-nearcast-style-foundation` is pushed and contains the new parent-consumption support.

---

### Task 2: Add Axent As A NearCast Third-Party Build Proof

**Files:**
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/.gitmodules`
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt`
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/scripts/Test-AxtpDependencyBoundary.ps1`
- Create: `/Users/qing/Desktop/sources/gitee/NearCast/tests/axent_build_proof_test.cpp`
- Add submodule: `/Users/qing/Desktop/sources/gitee/NearCast/third_party/axent`

- [ ] **Step 1: Add failing boundary assertions for Axent**

Append these checks to `/Users/qing/Desktop/sources/gitee/NearCast/scripts/Test-AxtpDependencyBoundary.ps1` after the existing top-level submodule checks:

```powershell
Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'set\(AXENT_BUILD_CONCRETE_TRANSPORT_DEPS OFF CACHE BOOL "" FORCE\)' `
    -Message "NearCast must provide concrete transport dependencies before adding Axent."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'set\(AXENT_USE_EXTERNAL_AXTP_RUNTIME ON CACHE BOOL "" FORCE\)' `
    -Message "NearCast must make Axent reuse the top-level AXTP runtime targets."

Assert-FileContains `
    -Path $cmakeLists `
    -Pattern 'add_subdirectory\(third_party/axent EXCLUDE_FROM_ALL\)' `
    -Message "NearCast must add Axent as a third-party subdirectory."

Assert-FileContains `
    -Path $gitmodules `
    -Pattern 'path = third_party/axent' `
    -Message "NearCast must track Axent as a top-level submodule."
```

Add `"third_party/axent/CMakeLists.txt"` to the required path list:

```powershell
foreach ($requiredPath in @(
        "third_party/hidapi/CMakeLists.txt",
        "third_party/IXWebSocket/CMakeLists.txt",
        "third_party/axtp-cpp-runtime/CMakeLists.txt",
        "third_party/axent/CMakeLists.txt"
    )) {
```

- [ ] **Step 2: Verify the boundary script fails**

Run on Windows PowerShell:

```powershell
Set-Location -LiteralPath (git rev-parse --show-toplevel)
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Test-AxtpDependencyBoundary.ps1
```

Expected: failure mentioning the missing `third_party/axent` or missing Axent CMake patterns.

- [ ] **Step 3: Add the Axent submodule**

Run:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
git submodule add -b codex/axent-nearcast-style-foundation https://github.com/Mostorm-Labs/Axent.git third_party/axent
git submodule update --init --recursive third_party/axent
```

Expected:

```bash
test -f third_party/axent/CMakeLists.txt
```

returns success.

- [ ] **Step 4: Add Axent CMake consumption**

In `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt`, after `add_subdirectory(third_party/axtp-cpp-runtime)`, insert:

```cmake
set(NEARCAST_ENABLE_AXENT_EMBEDDED ON CACHE BOOL "Build the experimental embedded Axent source provider.")

if(NEARCAST_ENABLE_AXENT_EMBEDDED)
    set(AXENT_BUILD_CONCRETE_TRANSPORT_DEPS OFF CACHE BOOL "" FORCE)
    set(AXENT_USE_EXTERNAL_AXTP_RUNTIME ON CACHE BOOL "" FORCE)
    set(AXENT_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/axent EXCLUDE_FROM_ALL)
    if(NOT TARGET axent::libaxent)
        message(FATAL_ERROR "NearCast expected axent::libaxent after adding third_party/axent.")
    endif()
endif()
```

Do not remove the existing top-level `third_party/IXWebSocket`, `third_party/hidapi`, or `third_party/axtp-cpp-runtime` setup.

- [ ] **Step 5: Add the Axent build proof test**

Create `/Users/qing/Desktop/sources/gitee/NearCast/tests/axent_build_proof_test.cpp`:

```cpp
#include <cassert>

#include "axent/host/axent_host.hpp"
#include "axent/version.hpp"

int main()
{
    assert(axent::product_name() != nullptr);

    axent::AxentHost host;
    axent::AxentHostOptions options;
    options.enable_mock_adapter = true;
    assert(host.start(options));
    assert(host.running());

    const auto devices = host.discover_devices();
    assert(!devices.empty());
    assert(devices.front().id == "mock-device-001");

    host.stop();
    assert(!host.running());
    return 0;
}
```

In `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt`, after the existing `add_test(NAME HidAxtpProtocolTest ...)` block, add:

```cmake
if(NEARCAST_ENABLE_AXENT_EMBEDDED)
    add_executable(AxentBuildProofTest
        tests/axent_build_proof_test.cpp
    )

    target_compile_features(AxentBuildProofTest PRIVATE cxx_std_17)
    target_link_libraries(AxentBuildProofTest PRIVATE
        axent::libaxent
    )

    add_test(NAME AxentBuildProofTest COMMAND AxentBuildProofTest)
endif()
```

- [ ] **Step 6: Update CI submodule checkout**

In both workflow files:

- `/Users/qing/Desktop/sources/gitee/NearCast/.github/workflows/windows-build.yml`
- `/Users/qing/Desktop/sources/gitee/NearCast/.github/workflows/windows-release.yml`

Update the submodule checkout command so it includes `third_party/axent`:

```powershell
git submodule update --init --recursive third_party/axtp-cpp-runtime third_party/hidapi third_party/IXWebSocket third_party/axent third_party/uxplay
```

Update the retry command the same way:

```powershell
git submodule update --init --recursive --force third_party/axtp-cpp-runtime third_party/hidapi third_party/IXWebSocket third_party/axent third_party/uxplay
```

Add the required path to each workflow's `foreach ($requiredPath in @(...))` list:

```powershell
"third_party/axent/CMakeLists.txt",
```

- [ ] **Step 7: Verify and commit NearCast Axent build proof**

Run on Windows:

```powershell
Set-Location -LiteralPath (git rev-parse --show-toplevel)
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Test-AxtpDependencyBoundary.ps1
cmake -S . -B build -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=OFF -DNEARCAST_ENABLE_AXENT_EMBEDDED=ON
cmake --build build --config Release --target AxentBuildProofTest
ctest --test-dir build -C Release -R AxentBuildProofTest --output-on-failure
git diff --check
```

Expected: boundary script passes, CMake configure succeeds, `AxentBuildProofTest` builds and passes, and `git diff --check` has no output.

Commit:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
git add .gitmodules CMakeLists.txt scripts/Test-AxtpDependencyBoundary.ps1 tests/axent_build_proof_test.cpp third_party/axent .github/workflows/windows-build.yml .github/workflows/windows-release.yml
git commit -m "build: add axent third-party proof"
```

---

### Task 3: Add NearCast Source Contract And Legacy HID Implementation Guard

**Files:**
- Create: `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/NearCastSource.h`
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/src/hid/HidAxtpRuntimeHost.h`
- Create: `/Users/qing/Desktop/sources/gitee/NearCast/tests/source_contract_compile_test.cpp`
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt`

- [ ] **Step 1: Add failing compile test**

Create `/Users/qing/Desktop/sources/gitee/NearCast/tests/source_contract_compile_test.cpp`:

```cpp
#include <type_traits>

#include "hid/HidAxtpRuntimeHost.h"
#include "sources/NearCastSource.h"

int main()
{
    static_assert(std::is_base_of_v<nearcast::sources::INearCastSource, HidAxtpRuntimeHost>);
    return 0;
}
```

Add this test target to `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt` after `LogTest`:

```cmake
add_executable(SourceContractCompileTest
    tests/source_contract_compile_test.cpp
)

target_compile_features(SourceContractCompileTest PRIVATE cxx_std_17)
target_include_directories(SourceContractCompileTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(SourceContractCompileTest PRIVATE
    UNICODE
    _UNICODE
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

add_test(NAME SourceContractCompileTest COMMAND SourceContractCompileTest)
```

- [ ] **Step 2: Run test and verify it fails to compile**

Run on Windows:

```powershell
Set-Location -LiteralPath (git rev-parse --show-toplevel)
cmake -S . -B build -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=OFF -DNEARCAST_ENABLE_AXENT_EMBEDDED=ON
cmake --build build --config Release --target SourceContractCompileTest
```

Expected: compilation fails because `sources/NearCastSource.h` does not exist.

- [ ] **Step 3: Add the source contract**

Create `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/NearCastSource.h`:

```cpp
#pragma once

#include <windows.h>

#include <functional>
#include <string_view>

#include <nlohmann/json.hpp>

#include "App.h"

class CastSourceCoordinator;

namespace nearcast::sources {

class INearCastSource {
public:
    using StatusChangedCallback = std::function<void()>;

    virtual ~INearCastSource() = default;

    virtual HRESULT Initialize(const HidAppOptions& options) = 0;
    virtual void SetSourceCoordinator(CastSourceCoordinator* coordinator) = 0;
    virtual void SetStatusChangedCallback(StatusChangedCallback callback) = 0;
    virtual HRESULT ForceStopForPrivacy(std::wstring_view reason) = 0;
    virtual nlohmann::json StatusSnapshot(bool includeSensitive) const = 0;
    virtual nlohmann::json PinCodeConfig(bool includeSensitive) const = 0;
    virtual nlohmann::json FlowControlState() const = 0;
    virtual nlohmann::json SetRenderFpsFromControl(nlohmann::json params) = 0;
    virtual nlohmann::json SetFlowPolicyFromControl(nlohmann::json params) = 0;
    virtual nlohmann::json RequestKeyFrameFromControl(nlohmann::json params) = 0;
    virtual nlohmann::json StopSessionFromControl(nlohmann::json params) = 0;
    virtual int Run() = 0;
    virtual void Shutdown() = 0;
};

} // namespace nearcast::sources
```

- [ ] **Step 4: Make the existing HID host implement the contract**

Modify `/Users/qing/Desktop/sources/gitee/NearCast/src/hid/HidAxtpRuntimeHost.h`:

```cpp
#include "sources/NearCastSource.h"
```

Change the class declaration to:

```cpp
class HidAxtpRuntimeHost final : public nearcast::sources::INearCastSource {
public:
    using StatusChangedCallback = nearcast::sources::INearCastSource::StatusChangedCallback;

    HidAxtpRuntimeHost();
    ~HidAxtpRuntimeHost() override;

    HRESULT Initialize(const HidAppOptions& options) override;
    void SetSourceCoordinator(CastSourceCoordinator* coordinator) override;
    void SetStatusChangedCallback(StatusChangedCallback callback) override;
    HRESULT ForceStopForPrivacy(std::wstring_view reason) override;
    nlohmann::json StatusSnapshot(bool includeSensitive) const override;
    nlohmann::json PinCodeConfig(bool includeSensitive) const override;
    nlohmann::json FlowControlState() const override;
    nlohmann::json SetRenderFpsFromControl(nlohmann::json params) override;
    nlohmann::json SetFlowPolicyFromControl(nlohmann::json params) override;
    nlohmann::json RequestKeyFrameFromControl(nlohmann::json params) override;
    nlohmann::json StopSessionFromControl(nlohmann::json params) override;
    int Run() override;
    void Shutdown() override;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};
```

Do not change `HidAxtpRuntimeHost.cpp` behavior in this task.

- [ ] **Step 5: Verify and commit**

Run on Windows:

```powershell
Set-Location -LiteralPath (git rev-parse --show-toplevel)
cmake --build build --config Release --target SourceContractCompileTest
ctest --test-dir build -C Release -R SourceContractCompileTest --output-on-failure
git diff --check
```

Expected: target builds, test passes, and `git diff --check` has no output.

Commit:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
git add CMakeLists.txt src/sources/NearCastSource.h src/hid/HidAxtpRuntimeHost.h tests/source_contract_compile_test.cpp
git commit -m "refactor: add nearcast source contract"
```

---

### Task 4: Route App HID Ownership Through The Source Contract

**Files:**
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/src/App.h`
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/src/App.cpp`

- [ ] **Step 1: Update App ownership type**

In `/Users/qing/Desktop/sources/gitee/NearCast/src/App.h`, add a forward declaration:

```cpp
namespace nearcast::sources { class INearCastSource; }
```

Replace:

```cpp
class HidAxtpRuntimeHost;
```

with no HID-specific forward declaration in `App.h`.

Replace the member:

```cpp
std::unique_ptr<HidAxtpRuntimeHost> hidHost_;
```

with:

```cpp
std::unique_ptr<nearcast::sources::INearCastSource> hidSource_;
```

- [ ] **Step 2: Update App.cpp references**

In `/Users/qing/Desktop/sources/gitee/NearCast/src/App.cpp`, keep:

```cpp
#include "hid/HidAxtpRuntimeHost.h"
```

Then replace HID member references:

```text
hidHost_ -> hidSource_
```

The `startHid` lambda should still construct the legacy HID implementation:

```cpp
hidSource_ = std::make_unique<HidAxtpRuntimeHost>();
hidSource_->SetSourceCoordinator(sourceCoordinator_.get());
const HRESULT hr = hidSource_->Initialize(options.hid);
if (FAILED(hr)) {
    LogHResult(L"HidAxtpRuntimeHost::Initialize", hr);
    hidSource_.reset();
    return hr;
}
sourceCoordinator_->RegisterSource(CastSource::Hid, [this](std::wstring_view reason) {
    return hidSource_ ? hidSource_->ForceStopForPrivacy(reason) : S_OK;
});
```

All existing status/control lambdas should call `hidSource_` through the same method names they used on `hidHost_`.

- [ ] **Step 3: Verify no stale `hidHost_` member usage remains**

Run:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
rg -n "hidHost_" src/App.h src/App.cpp
```

Expected: no output.

- [ ] **Step 4: Build and commit**

Run on Windows:

```powershell
Set-Location -LiteralPath (git rev-parse --show-toplevel)
cmake --build build --config Release --target nearcast SourceContractCompileTest ControlPlaneBrokerTest
ctest --test-dir build -C Release -R "SourceContractCompileTest|ControlPlaneBrokerTest" --output-on-failure
git diff --check
```

Expected: `nearcast`, `SourceContractCompileTest`, and `ControlPlaneBrokerTest` build; both tests pass.

Commit:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
git add src/App.h src/App.cpp
git commit -m "refactor: route hid source through contract"
```

---

### Task 5: Add Axent Media Frame Conversion

**Files:**
- Create: `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/AxentMediaBridge.h`
- Create: `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/AxentMediaBridge.cpp`
- Create: `/Users/qing/Desktop/sources/gitee/NearCast/tests/axent_media_bridge_test.cpp`
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt`

- [ ] **Step 1: Add failing conversion test**

Create `/Users/qing/Desktop/sources/gitee/NearCast/tests/axent_media_bridge_test.cpp`:

```cpp
#include <cassert>
#include <cstdint>

#include "axent/media/media_frame.hpp"
#include "sources/AxentMediaBridge.h"

int main()
{
    nearcast::sources::AxentMediaBridge bridge;

    axent::MediaFrame video;
    video.kind = axent::MediaKind::Video;
    video.codec = axent::MediaCodec::H264;
    video.stream_id = 4097;
    video.sequence_id = 7;
    video.cursor = 12345;
    video.payload = {0x00, 0x00, 0x01, 0x65};

    const auto convertedVideo = bridge.Convert(video);
    assert(convertedVideo.has_value());
    assert(convertedVideo->kind == axtp::mediahost::MediaKind::Video);
    assert(convertedVideo->stream.streamId == 4097);
    assert(convertedVideo->stream.seqId == 7);
    assert(convertedVideo->stream.cursor == 12345);
    assert(convertedVideo->stream.data.size() == 4);

    axent::MediaFrame audio;
    audio.kind = axent::MediaKind::Audio;
    audio.codec = axent::MediaCodec::Aac;
    audio.stream_id = 8193;
    audio.sequence_id = 9;
    audio.cursor = 45678;
    audio.payload = {0x11, 0x22};

    const auto convertedAudio = bridge.Convert(audio);
    assert(convertedAudio.has_value());
    assert(convertedAudio->kind == axtp::mediahost::MediaKind::Audio);
    assert(convertedAudio->stream.streamId == 8193);

    axent::MediaFrame unsupported;
    unsupported.kind = axent::MediaKind::Video;
    unsupported.codec = axent::MediaCodec::Opaque;
    unsupported.payload = {0x01};
    assert(!bridge.Convert(unsupported).has_value());

    const auto stats = bridge.Stats();
    assert(stats.videoFrames == 1);
    assert(stats.audioFrames == 1);
    assert(stats.unsupportedCodecDrops == 1);
    return 0;
}
```

Add the test to `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt` inside `if(NEARCAST_ENABLE_AXENT_EMBEDDED)`:

```cmake
add_executable(AxentMediaBridgeTest
    tests/axent_media_bridge_test.cpp
    src/sources/AxentMediaBridge.cpp
)

target_compile_features(AxentMediaBridgeTest PRIVATE cxx_std_17)
target_include_directories(AxentMediaBridgeTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(AxentMediaBridgeTest PRIVATE
    axent::libaxent
    axtp_media_profile
)

add_test(NAME AxentMediaBridgeTest COMMAND AxentMediaBridgeTest)
```

- [ ] **Step 2: Run test and verify it fails to compile**

Run on Windows:

```powershell
Set-Location -LiteralPath (git rev-parse --show-toplevel)
cmake --build build --config Release --target AxentMediaBridgeTest
```

Expected: compile fails because `sources/AxentMediaBridge.h` does not exist.

- [ ] **Step 3: Implement AxentMediaBridge**

Create `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/AxentMediaBridge.h`:

```cpp
#pragma once

#include <cstdint>
#include <optional>

#include "axent/media/media_frame.hpp"
#include "profiles/media/media_host.hpp"

namespace nearcast::sources {

struct AxentMediaBridgeStats {
    std::uint64_t videoFrames = 0;
    std::uint64_t audioFrames = 0;
    std::uint64_t unsupportedKindDrops = 0;
    std::uint64_t unsupportedCodecDrops = 0;
};

struct AxentMediaPayload {
    axtp::mediahost::MediaKind kind = axtp::mediahost::MediaKind::Video;
    axtp::StreamPayload stream;
};

class AxentMediaBridge {
public:
    std::optional<AxentMediaPayload> Convert(const axent::MediaFrame& frame);
    AxentMediaBridgeStats Stats() const;

private:
    AxentMediaBridgeStats stats_;
};

} // namespace nearcast::sources
```

Create `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/AxentMediaBridge.cpp`:

```cpp
#include "sources/AxentMediaBridge.h"

namespace nearcast::sources {
namespace {

bool SupportedCodec(axent::MediaKind kind, axent::MediaCodec codec)
{
    if (kind == axent::MediaKind::Video) {
        return codec == axent::MediaCodec::H264;
    }
    if (kind == axent::MediaKind::Audio) {
        return codec == axent::MediaCodec::Aac || codec == axent::MediaCodec::Pcm;
    }
    return false;
}

} // namespace

std::optional<AxentMediaPayload> AxentMediaBridge::Convert(const axent::MediaFrame& frame)
{
    AxentMediaPayload payload;
    if (frame.kind == axent::MediaKind::Video) {
        payload.kind = axtp::mediahost::MediaKind::Video;
    } else if (frame.kind == axent::MediaKind::Audio) {
        payload.kind = axtp::mediahost::MediaKind::Audio;
    } else {
        ++stats_.unsupportedKindDrops;
        return std::nullopt;
    }

    if (!SupportedCodec(frame.kind, frame.codec)) {
        ++stats_.unsupportedCodecDrops;
        return std::nullopt;
    }

    payload.stream.streamId = frame.stream_id;
    payload.stream.seqId = static_cast<std::uint32_t>(frame.sequence_id);
    payload.stream.cursor = frame.cursor;
    payload.stream.data.assign(frame.payload.begin(), frame.payload.end());

    if (payload.kind == axtp::mediahost::MediaKind::Video) {
        ++stats_.videoFrames;
    } else {
        ++stats_.audioFrames;
    }
    return payload;
}

AxentMediaBridgeStats AxentMediaBridge::Stats() const
{
    return stats_;
}

} // namespace nearcast::sources
```

- [ ] **Step 4: Verify and commit**

Run on Windows:

```powershell
Set-Location -LiteralPath (git rev-parse --show-toplevel)
cmake --build build --config Release --target AxentMediaBridgeTest
ctest --test-dir build -C Release -R AxentMediaBridgeTest --output-on-failure
git diff --check
```

Expected: `AxentMediaBridgeTest` passes and `git diff --check` has no output.

Commit:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
git add CMakeLists.txt src/sources/AxentMediaBridge.h src/sources/AxentMediaBridge.cpp tests/axent_media_bridge_test.cpp
git commit -m "feat: add axent media bridge"
```

---

### Task 6: Add Optional Embedded Axent Source Provider

**Files:**
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/src/App.h`
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/src/App.cpp`
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/src/main.cpp`
- Create: `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/EmbeddedAxentSource.h`
- Create: `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/EmbeddedAxentSource.cpp`
- Create: `/Users/qing/Desktop/sources/gitee/NearCast/tests/embedded_axent_source_test.cpp`
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt`
- Modify: `/Users/qing/Desktop/sources/gitee/NearCast/README.md`

- [ ] **Step 1: Add failing EmbeddedAxentSource test**

Create `/Users/qing/Desktop/sources/gitee/NearCast/tests/embedded_axent_source_test.cpp`:

```cpp
#include <cassert>

#include "sources/EmbeddedAxentSource.h"

int main()
{
    HidAppOptions options;
    options.provider = HidProviderMode::AxentEmbedded;

    nearcast::sources::EmbeddedAxentSource source;
    assert(SUCCEEDED(source.Initialize(options)));

    const auto status = source.StatusSnapshot(false);
    assert(status.at("backend").at("backendType") == "axent-embedded");
    assert(status.at("backend").at("state") == "ready");
    assert(status.at("backend").at("connected") == true);

    const auto flow = source.FlowControlState();
    assert(flow.at("provider") == "axent-embedded");
    assert(flow.at("mediaLease") == true);

    const auto stopped = source.StopSessionFromControl({});
    assert(stopped.at("accepted") == true);

    source.Shutdown();
    return 0;
}
```

Add this target to `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt` inside `if(NEARCAST_ENABLE_AXENT_EMBEDDED)`:

```cmake
add_executable(EmbeddedAxentSourceTest
    tests/embedded_axent_source_test.cpp
    src/sources/EmbeddedAxentSource.cpp
    src/sources/AxentMediaBridge.cpp
)

target_compile_features(EmbeddedAxentSourceTest PRIVATE cxx_std_17)
target_include_directories(EmbeddedAxentSourceTest PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(EmbeddedAxentSourceTest PRIVATE
    UNICODE
    _UNICODE
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    NEARCAST_ENABLE_AXENT_EMBEDDED=1
)
target_link_libraries(EmbeddedAxentSourceTest PRIVATE
    axent::libaxent
    axtp_media_profile
)

add_test(NAME EmbeddedAxentSourceTest COMMAND EmbeddedAxentSourceTest)
```

- [ ] **Step 2: Run test and verify it fails to compile**

Run on Windows:

```powershell
Set-Location -LiteralPath (git rev-parse --show-toplevel)
cmake --build build --config Release --target EmbeddedAxentSourceTest
```

Expected: compile fails because `EmbeddedAxentSource.h` and `HidProviderMode` do not exist.

- [ ] **Step 3: Add provider mode**

In `/Users/qing/Desktop/sources/gitee/NearCast/src/App.h`, add after `enum class HidH264FeedMode`:

```cpp
enum class HidProviderMode {
    Legacy,
    AxentEmbedded,
};
```

Add this field to `HidAppOptions`:

```cpp
HidProviderMode provider = HidProviderMode::Legacy;
```

- [ ] **Step 4: Implement EmbeddedAxentSource**

Create `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/EmbeddedAxentSource.h`:

```cpp
#pragma once

#include <condition_variable>
#include <mutex>
#include <string>

#include "axent/host/axent_host.hpp"
#include "sources/AxentMediaBridge.h"
#include "sources/NearCastSource.h"

namespace nearcast::sources {

class EmbeddedAxentSource final : public INearCastSource {
public:
    EmbeddedAxentSource();
    ~EmbeddedAxentSource() override;

    HRESULT Initialize(const HidAppOptions& options) override;
    void SetSourceCoordinator(CastSourceCoordinator* coordinator) override;
    void SetStatusChangedCallback(StatusChangedCallback callback) override;
    HRESULT ForceStopForPrivacy(std::wstring_view reason) override;
    nlohmann::json StatusSnapshot(bool includeSensitive) const override;
    nlohmann::json PinCodeConfig(bool includeSensitive) const override;
    nlohmann::json FlowControlState() const override;
    nlohmann::json SetRenderFpsFromControl(nlohmann::json params) override;
    nlohmann::json SetFlowPolicyFromControl(nlohmann::json params) override;
    nlohmann::json RequestKeyFrameFromControl(nlohmann::json params) override;
    nlohmann::json StopSessionFromControl(nlohmann::json params) override;
    int Run() override;
    void Shutdown() override;

private:
    void NotifyStatusChanged();

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool initialized_ = false;
    bool stopping_ = false;
    CastSourceCoordinator* coordinator_ = nullptr;
    StatusChangedCallback statusChanged_;
    axent::AxentHost host_;
    axent::SessionLease lease_;
    AxentMediaBridge bridge_;
};

} // namespace nearcast::sources
```

Create `/Users/qing/Desktop/sources/gitee/NearCast/src/sources/EmbeddedAxentSource.cpp`:

```cpp
#include "sources/EmbeddedAxentSource.h"

#include <cstdint>
#include <utility>

#include <windows.h>

namespace nearcast::sources {
namespace {

nlohmann::json NotSupportedResult()
{
    return {
        {"accepted", false},
        {"statusCode", static_cast<std::uint16_t>(axtp::ErrorCode::NotSupported)},
    };
}

} // namespace

EmbeddedAxentSource::EmbeddedAxentSource() = default;

EmbeddedAxentSource::~EmbeddedAxentSource()
{
    Shutdown();
}

HRESULT EmbeddedAxentSource::Initialize(const HidAppOptions&)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (initialized_) {
        return S_OK;
    }

    axent::AxentHostOptions options;
    options.enable_mock_adapter = true;
    if (!host_.start(options)) {
        return E_FAIL;
    }

    const auto devices = host_.discover_devices();
    if (devices.empty()) {
        host_.stop();
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }

    axent::SessionAcquireRequest request;
    request.client_id = "nearcast";
    request.device_id = devices.front().id;
    request.media = true;
    lease_ = host_.acquire_session(request);
    if (!lease_.acquired) {
        host_.stop();
        return HRESULT_FROM_WIN32(ERROR_BUSY);
    }

    initialized_ = true;
    stopping_ = false;
    return S_OK;
}

void EmbeddedAxentSource::SetSourceCoordinator(CastSourceCoordinator* coordinator)
{
    std::lock_guard<std::mutex> lock(mutex_);
    coordinator_ = coordinator;
}

void EmbeddedAxentSource::SetStatusChangedCallback(StatusChangedCallback callback)
{
    std::lock_guard<std::mutex> lock(mutex_);
    statusChanged_ = std::move(callback);
}

HRESULT EmbeddedAxentSource::ForceStopForPrivacy(std::wstring_view)
{
    Shutdown();
    return S_OK;
}

nlohmann::json EmbeddedAxentSource::StatusSnapshot(bool) const
{
    const auto flow = FlowControlState();
    std::lock_guard<std::mutex> lock(mutex_);
    return {
        {"receiverState", initialized_ ? "ready" : "disabled"},
        {"receiverPhase", lease_.acquired ? "idle" : "stopped"},
        {"backend", {
            {"backendType", "axent-embedded"},
            {"state", initialized_ ? "ready" : "stopped"},
            {"connected", lease_.acquired},
            {"deviceId", lease_.device_id},
        }},
        {"flowControl", flow},
    };
}

nlohmann::json EmbeddedAxentSource::PinCodeConfig(bool) const
{
    return nlohmann::json::object();
}

nlohmann::json EmbeddedAxentSource::FlowControlState() const
{
    const auto stats = bridge_.Stats();
    std::lock_guard<std::mutex> lock(mutex_);
    return {
        {"provider", "axent-embedded"},
        {"mediaLease", lease_.acquired},
        {"targetRenderFps", nullptr},
        {"dropMode", "relay-bounded"},
        {"videoQueueFrames", 0},
        {"lateFrameThresholdMs", nullptr},
        {"overlayEnabled", false},
        {"bridgeVideoFrames", stats.videoFrames},
        {"bridgeAudioFrames", stats.audioFrames},
        {"bridgeUnsupportedKindDrops", stats.unsupportedKindDrops},
        {"bridgeUnsupportedCodecDrops", stats.unsupportedCodecDrops},
    };
}

nlohmann::json EmbeddedAxentSource::SetRenderFpsFromControl(nlohmann::json)
{
    return NotSupportedResult();
}

nlohmann::json EmbeddedAxentSource::SetFlowPolicyFromControl(nlohmann::json)
{
    return NotSupportedResult();
}

nlohmann::json EmbeddedAxentSource::RequestKeyFrameFromControl(nlohmann::json)
{
    return NotSupportedResult();
}

nlohmann::json EmbeddedAxentSource::StopSessionFromControl(nlohmann::json)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (lease_.acquired) {
            host_.release_session(lease_.session_id, "nearcast-stop-session");
            lease_ = {};
        }
    }
    NotifyStatusChanged();
    return {
        {"accepted", true},
        {"provider", "axent-embedded"},
    };
}

int EmbeddedAxentSource::Run()
{
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [this]() { return stopping_; });
    return 0;
}

void EmbeddedAxentSource::Shutdown()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (lease_.acquired) {
            host_.release_session(lease_.session_id, "nearcast-shutdown");
            lease_ = {};
        }
        host_.stop();
        initialized_ = false;
        stopping_ = true;
    }
    cv_.notify_all();
    NotifyStatusChanged();
}

void EmbeddedAxentSource::NotifyStatusChanged()
{
    StatusChangedCallback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback = statusChanged_;
    }
    if (callback) {
        callback();
    }
}

} // namespace nearcast::sources
```

- [ ] **Step 5: Add provider parsing**

In `/Users/qing/Desktop/sources/gitee/NearCast/src/main.cpp`, add helper functions near the existing HID flow helpers:

```cpp
const wchar_t* HidProviderModeName(HidProviderMode provider)
{
    switch (provider) {
    case HidProviderMode::Legacy:
        return L"legacy";
    case HidProviderMode::AxentEmbedded:
        return L"axent-embedded";
    }
    return L"legacy";
}

HidProviderMode ParseHidProviderModeOrKeep(const std::wstring& value, HidProviderMode current)
{
    if (value == L"legacy") {
        return HidProviderMode::Legacy;
    }
    if (value == L"axent-embedded") {
        return HidProviderMode::AxentEmbedded;
    }
    Log::Write(L"Unknown --hid-provider value ignored: %s", value.c_str());
    return current;
}
```

In `ParseCommandLine()`, add:

```cpp
} else if (arg == L"--hid-provider" && i + 1 < argc) {
    options.hid.provider = ParseHidProviderModeOrKeep(argv[++i], options.hid.provider);
```

In the HID options log line, add the provider field:

```cpp
provider=%s
```

and pass:

```cpp
HidProviderModeName(options.hid.provider),
```

- [ ] **Step 6: Wire provider selection in App.cpp**

In `/Users/qing/Desktop/sources/gitee/NearCast/src/App.cpp`, add:

```cpp
#include "sources/EmbeddedAxentSource.h"
```

guarded by:

```cpp
#if defined(NEARCAST_ENABLE_AXENT_EMBEDDED)
#include "sources/EmbeddedAxentSource.h"
#endif
```

In the `startHid` lambda, replace the construction line with:

```cpp
#if defined(NEARCAST_ENABLE_AXENT_EMBEDDED)
        if (options.hid.provider == HidProviderMode::AxentEmbedded) {
            hidSource_ = std::make_unique<nearcast::sources::EmbeddedAxentSource>();
        } else
#endif
        {
            hidSource_ = std::make_unique<HidAxtpRuntimeHost>();
        }
```

Immediately before that block, add the unsupported-provider guard:

```cpp
#if !defined(NEARCAST_ENABLE_AXENT_EMBEDDED)
        if (options.hid.provider == HidProviderMode::AxentEmbedded) {
            Log::Write(L"Axent embedded HID provider was requested but this build was not compiled with NEARCAST_ENABLE_AXENT_EMBEDDED=ON.");
            return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
        }
#endif
```

- [ ] **Step 7: Add embedded source to nearcast target**

In `/Users/qing/Desktop/sources/gitee/NearCast/CMakeLists.txt`, after the `nearcast` target is created, add:

```cmake
if(NEARCAST_ENABLE_AXENT_EMBEDDED)
    target_sources(nearcast PRIVATE
        src/sources/AxentMediaBridge.cpp
        src/sources/EmbeddedAxentSource.cpp
    )
    target_compile_definitions(nearcast PRIVATE NEARCAST_ENABLE_AXENT_EMBEDDED=1)
    target_link_libraries(nearcast PRIVATE axent::libaxent)
endif()
```

- [ ] **Step 8: Document the provider**

In `/Users/qing/Desktop/sources/gitee/NearCast/README.md`, add under the HID startup examples:

```markdown
Experimental Axent embedded provider:

```powershell
.\build\Release\nearcast.exe --source hid --hid-provider axent-embedded --log
```

This provider links `libaxent` in-process and uses Axent's current mock device/session path. It is for integration validation only; production HID still uses `--hid-provider legacy` until Axent's real HID/AXTP adapter passes hardware regression.
```
```

- [ ] **Step 9: Verify and commit**

Run on Windows:

```powershell
Set-Location -LiteralPath (git rev-parse --show-toplevel)
cmake -S . -B build -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=OFF -DNEARCAST_ENABLE_AXENT_EMBEDDED=ON
cmake --build build --config Release --target EmbeddedAxentSourceTest nearcast
ctest --test-dir build -C Release -R "EmbeddedAxentSourceTest|AxentMediaBridgeTest|AxentBuildProofTest|SourceContractCompileTest|ControlPlaneBrokerTest" --output-on-failure
git diff --check
```

Expected: configure succeeds, `EmbeddedAxentSourceTest` and `nearcast` build, selected tests pass, and `git diff --check` has no output.

Commit:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
git add CMakeLists.txt README.md src/App.h src/App.cpp src/main.cpp src/sources/EmbeddedAxentSource.h src/sources/EmbeddedAxentSource.cpp tests/embedded_axent_source_test.cpp
git commit -m "feat: add embedded axent source provider"
```

---

### Task 7: Final Validation And Documentation Check

**Files:**
- Modify if needed: `/Users/qing/Desktop/sources/gitee/NearCast/README.md`
- Read-only verification: all files changed by Tasks 0-6

- [ ] **Step 1: Run complete Windows verification**

Run on Windows:

```powershell
Set-Location -LiteralPath (git rev-parse --show-toplevel)
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\Test-AxtpDependencyBoundary.ps1
cmake -S . -B build -A x64 -DNEARCAST_ENABLE_AIRPLAY_UXPLAY=OFF -DNEARCAST_ENABLE_AXENT_EMBEDDED=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
git diff --check
```

Expected:

- AXTP dependency boundary check passes.
- Configure succeeds.
- Release build succeeds.
- All enabled tests pass.
- `git diff --check` prints no output.

- [ ] **Step 2: Verify production fallback remains the default**

Run:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
rg -n "HidProviderMode::Legacy|provider = HidProviderMode::Legacy|--hid-provider" src README.md
```

Expected:

- `HidAppOptions` defaults to `HidProviderMode::Legacy`.
- README documents `axent-embedded` as experimental.
- App construction still creates `HidAxtpRuntimeHost` unless `AxentEmbedded` is requested and compiled.

- [ ] **Step 3: Verify no Phase 3 replacement was performed**

Run:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
test -f src/hid/HidAxtpRuntimeHost.cpp
rg -n "axtp::mediahost::installMediaHostHandlers|transports/hidapi/hid_transport.hpp|video.requestKeyFrame" src/hid/HidAxtpRuntimeHost.cpp
```

Expected: the file exists and still contains the real legacy HID/AXTP runtime code.

- [ ] **Step 4: Commit final docs only if documentation changed**

Run:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
git diff --quiet -- README.md
```

Expected: exit code `0` when README already matches the plan. If this command exits `1`, review the README diff and commit the correction:

```bash
cd /Users/qing/Desktop/sources/gitee/NearCast
git add README.md
git commit -m "docs: clarify axent provider rollout"
```

---

## Self-Review

Spec coverage:

- Phase 0 Axent third-party build proof: Tasks 1 and 2.
- Phase 1 source contract: Tasks 3 and 4.
- Phase 2 embedded mock path: Tasks 5 and 6.
- Production fallback rule: Task 7.
- Phase 3 and Phase 4 are intentionally excluded because Axent real HID adapter and daemon media data plane are not complete.

Placeholder scan:

- No task uses unresolved file paths.
- No task requires unnamed behavior.
- Axent branch and repositories are specified explicitly.

Type consistency:

- Source contract uses `nearcast::sources::INearCastSource`.
- Legacy HID class remains `HidAxtpRuntimeHost`.
- Embedded source class is `nearcast::sources::EmbeddedAxentSource`.
- Provider enum is `HidProviderMode`.
- CMake option is `NEARCAST_ENABLE_AXENT_EMBEDDED`.
