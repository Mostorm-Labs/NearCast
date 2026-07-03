#include "sources/EmbeddedAxentSource.h"

#include <iostream>

namespace {

int fail(const char* message)
{
    std::cerr << message << '\n';
    return 1;
}

} // namespace

int main()
{
    HidAppOptions options;
    options.provider = HidProviderMode::AxentEmbedded;

    nearcast::sources::EmbeddedAxentSource source;
    if (FAILED(source.Initialize(options))) {
        return fail("Embedded Axent source should initialize");
    }

    const auto status = source.StatusSnapshot(false);
    if (status.at("backend").at("backendType") != "axent-embedded") {
        return fail("backendType should be axent-embedded");
    }
    if (status.at("backend").at("state") != "ready") {
        return fail("backend state should be ready");
    }
    if (status.at("backend").at("connected") != true) {
        return fail("backend should be connected after initialize");
    }

    const auto flow = source.FlowControlState();
    if (flow.at("provider") != "axent-embedded") {
        return fail("flow provider should be axent-embedded");
    }
    if (flow.at("mediaLease") != true) {
        return fail("flow should report an acquired media lease");
    }
    if (!flow.contains("bridgeVideoFrames") ||
        !flow.contains("bridgeAudioFrames") ||
        !flow.contains("bridgeUnsupportedKindDrops") ||
        !flow.contains("bridgeUnsupportedCodecDrops")) {
        return fail("flow should expose bridge stats using bridge* field names");
    }

    const auto stopped = source.StopSessionFromControl({});
    if (stopped.at("accepted") != true) {
        return fail("control stop should be accepted");
    }
    const auto stoppedFlow = source.FlowControlState();
    if (stoppedFlow.at("mediaLease") != false) {
        return fail("control stop should release the media lease");
    }

    if (FAILED(source.Initialize(options))) {
        return fail("Embedded Axent source should reinitialize after control stop");
    }
    const auto reinitializedFlow = source.FlowControlState();
    if (reinitializedFlow.at("mediaLease") != true) {
        return fail("reinitialize should reacquire a media lease");
    }

    source.Shutdown();
    source.Shutdown();
    if (source.FlowControlState().at("mediaLease") != false) {
        return fail("shutdown should leave the media lease released");
    }
    return 0;
}
