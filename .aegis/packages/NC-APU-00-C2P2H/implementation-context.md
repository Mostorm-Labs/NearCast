# C2P2H authorized NTP stop synchronization amendment

## User authorization

On 2026-10-16 the user explicitly selected "一并修复线程回收（推荐）"
after being told the stop wakeup could be lost before the NTP wait begins,
delaying disconnect about three seconds. This supplements, not supersedes,
NC-APU-00-C2P2. Preserve its uncommitted password repair and all failed runs.

## Frozen behavior and design preflight

Baseline parent 6027834db19f4962e3690b2d336c4d65ef0503c6, native
789ec2d2ff2349e08e2340c131f913c3a823dccb. The worker checks running,
receives a UDP response, then unconditionally enters a three-second wait.
Stop sets running=false and signals before joining. A signal during receive
can be lost. Check running again under wait_mutex before waiting, using
run_mutex only to read the predicate. Stop releases run_mutex before taking
wait_mutex, so the combined worker check cannot invert the owner lock order.
Normal polling, NTP calculations, timestamps and socket timeouts do not change.

H1 uses the actual raop_ntp.c in a test-only translation unit, interposing only
recvfrom return and completed condition signal with Win32 events. Hold the
worker before its wait, let stop complete its signal, then release the worker.
No sleeps select the race, no private state is inspected, no test hook enters
the production target. H2 retains worker lifecycle and real socket teardown
regressions with their original deadlines. H3 is full Windows Release, boundary,
diff and independent recursive candidate validation together with C2P2.

First incomplete action: add and run H1 against unchanged production NTP code.
Unresolved semantic decisions: none. Authority/scope/verification conflicts: none.
