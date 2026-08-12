#include "runtime/WindowsRuntimePrerequisites.h"

#include <iostream>

namespace {

bool expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << message << '\n';
        return false;
    }
    return true;
}

} // namespace

int main()
{
    using nearcast::runtime::IsVcRuntimeVersionSufficient;
    using nearcast::runtime::VcRuntimeVersion;

    bool ok = true;
    ok &= expect(!IsVcRuntimeVersionSufficient({14, 44, 35211, 0, false}),
                 "an uninstalled runtime must be rejected");
    ok &= expect(!IsVcRuntimeVersionSufficient({14, 43, 99999, 999, true}),
                 "an older minor version must be rejected");
    ok &= expect(!IsVcRuntimeVersionSufficient({14, 44, 35210, 999, true}),
                 "an older build must be rejected");
    ok &= expect(IsVcRuntimeVersionSufficient({14, 44, 35211, 0, true}),
                 "the exact minimum version must be accepted");
    ok &= expect(IsVcRuntimeVersionSufficient({14, 44, 35211, 1, true}),
                 "a newer revision must be accepted");
    ok &= expect(IsVcRuntimeVersionSufficient({14, 51, 36231, 0, true}),
                 "a newer runtime must be accepted");
    ok &= expect(IsVcRuntimeVersionSufficient({15, 0, 0, 0, true}),
                 "a newer major version must be accepted");
    return ok ? 0 : 1;
}
