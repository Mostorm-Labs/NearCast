# C2P2 password attempt lifetime repair

## User authorization

At baseline 6027834db19f4962e3690b2d336c4d65ef0503c6 the user confirmed
the phone remained in its password dialog until manual cancellation. They
explicitly requested: "现在修复". The 09:57:11 password-required event had no
admission and its secret was already cleared before the display update.

## Frozen behavior

Current TCP callback scope owns random password/display handles; release clears
it. Native Digest nonce remains per TCP. Replace only the opted-in service's
pending-secret owner with a bounded map keyed by completed pair-verify key.
An optional native request/result seam supplies a request-local code copy,
then revalidates attempt/challenge/expiry before accepting Digest success.
Legacy and unconfigured native random-password callbacks remain unchanged.

Prepare: reserve or attach a pending attempt after verified peer proof, with a
fixed 120-second deadline. Commit: consume a successfully authenticated attempt,
clear display and bind handles to its context/admitted session. Abort: TCP
release drops only its reference, not the pending attempt. Expiry/stop clears
the attempt; reconnect does not extend its deadline. New casting after complete
teardown is a new attempt. Pending pool <= 3*N+4 (maximum 52), not media capacity.

Password callbacks are serialized under the bounded auth-owner mutex and must
not re-enter service APIs. Native verification uses a per-context copied code,
so owner polling cannot race its bytes; result revalidation prevents expiry or
rotation between copy/verification from authorizing stale state. The external
owner calls poll() (probe 250ms) for timely secret display expiry; request/result
also enforce deadlines independently. No worker callback performs file I/O.

Map L1 to peer-key attempt attachment; L2 to expiry, consume, nonce and bounds;
L3 to Windows/recursive verification. First action is the actual socket RED.
Unresolved semantic decisions: none. Authority/scope/verification conflicts:
none. Existing auth state and all prior evidence are preserved as history.
