# NearHub Cast User-Facing Branding Design

**Intent:** Rename the receiver's user-facing product name to **NearHub Cast** while preserving existing executable, script, protocol, log, and upgrade compatibility identifiers.

**Goals:**
- Use `NearHub Cast` in Windows file metadata, runtime UI, CLI help, installer UI, Tools Manager copy, diagnostics messages, and user documentation.
- Use `NearHub Cast joined` for the user-visible cast-channel admission message.
- Keep `nearcast.exe`, Run scripts, launcher arguments, protocol/event names, log filenames, mutexes, registry keys, and release asset names unchanged.

**Non-goals:** Rename binaries, scripts, protocol identifiers, installation directories, registry keys, or existing release asset URLs. Change the AirPlay default discovery name in this pass.

**Constraints:** `NearCast` must not appear in user-facing copy. Internal compatibility identifiers may retain `NearCast`/`nearcast`. Existing control/media behavior is unchanged.

**Approach:** Update the narrow set of product metadata, runtime copy, installer copy, Tools Manager copy, and documentation strings. Leave compatibility identifiers and generated package filenames untouched. Add focused text checks where existing test infrastructure supports them, then run the affected Windows target/test, boundary check, `git diff --check`, and clean recursive checkout validation.
