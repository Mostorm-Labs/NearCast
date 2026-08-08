#include <iostream>

#include "control_session_state.h"

namespace {

int failures = 0;

void Expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

} // namespace

int main()
{
    using uxplay_control::SessionState;
    using uxplay_control::StopState;

    SessionState state;
    Expect(state.ConnectionOpened(), "the first connection must be reported");
    Expect(!state.CanAnnounceMediaStart(),
           "an open connection without client admission must not start a session");
    Expect(!state.TryAnnounceMediaStart(),
           "media before client admission must be rejected");

    state.NoteClientAdmitted();
    Expect(state.TryAnnounceMediaStart(),
           "the first media packet after admission must start the session");
    Expect(!state.TryAnnounceMediaStart(),
           "later media packets must not announce a duplicate start");
    Expect(state.TakeStopState() == StopState::Mirror,
           "explicit stop must report and revoke an active mirror session");
    Expect(!state.TryAnnounceMediaStart(),
           "late media from the stopped connection must remain rejected");

    state.NoteClientAdmitted();
    Expect(state.TryAnnounceMediaStart(),
           "a newly admitted client must be able to start a new session");
    Expect(state.ConnectionClosed(),
           "closing the last connection must stop an announced session");
    Expect(state.openConnections == 0,
           "the last connection close must leave a zero connection count");
    Expect(!state.clientAdmitted,
           "closing the last connection must revoke client admission");

    Expect(state.ConnectionOpened(), "a later connection must become the first connection");
    state.NotePinPrompt();
    Expect(state.TakeStopState() == StopState::PinPrompt,
           "explicit stop must consume a pending PIN prompt");
    Expect(state.TakeStopState() == StopState::None,
           "the consumed prompt must not produce a duplicate stop");
    Expect(!state.ConnectionClosed(),
           "closing a PIN-only connection must not report a cast session stop");

    if (failures != 0) {
        return 1;
    }
    std::cout << "UxPlay control session state tests passed\n";
    return 0;
}
