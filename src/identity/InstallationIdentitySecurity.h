#pragma once

#include <windows.h>

namespace nearcast::identity::detail {

// These helpers deliberately validate security descriptor semantics rather
// than only the protected-DACL bit. They are shared by the handle-based path
// checks and focused Windows behavior tests.
bool HasTrustedIdentityOwner(PSECURITY_DESCRIPTOR descriptor);
bool HasExpectedIdentityAccess(PSECURITY_DESCRIPTOR descriptor, bool directory);
bool HasUntrustedWriteAccess(PSECURITY_DESCRIPTOR descriptor);
bool HasUntrustedTakeoverAccess(PSECURITY_DESCRIPTOR descriptor);

} // namespace nearcast::identity::detail
