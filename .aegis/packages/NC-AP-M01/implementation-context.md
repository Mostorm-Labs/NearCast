# NC-AP-M01 mixed receiver execution context

User request 2026-10-19: pause password/teardown optimization; integrate and
start AirPlay plus NT10 at capacity 4, auto-fit-content, password disabled.

Repository: github Mostorm-Labs/NearCast. Actual working root nc-msp-08-w9;
HEAD cbe13ea024d7fb1add3348cc1de3170867f103ea. Preserve the previously verified
cbc0a2b975d31cb3a6fcefcd6d45e451d995efda snapshot including the native
a681cc90fc7ea6a48e96609eddead3bdade85a8e snapshot; do not reset the dirty tree.

Current explicit AirPlay entry starts no HID provider, so NT10 cannot join it.
Ordinary App still uses the Legacy AirPlay host; this slice adds a real opt-in
mixed validation owner, not the entire normal ControlPlane migration.

ImplementationDesignPreflight: one existing concurrent runtime owns both
product pipelines. A new injected-runtime HID owner starts Axent contracts,
inventory and HidReceiverProvider. It never stops its injected graph. The
entry alone drains retention and routes exact identities to either protocol.
An owner-level retired inventory-generation fence prevents automatic reacquire
after receiver withdrawal without changing old HID-only retry semantics.
HID host failure/stop only unwinds its own leases. Whole-entry stop joins the
AirPlay service and both providers before stopping the graph. Synthetic child
tests disable physical adapters; real launch enables the existing NA20/H265
compatibility settings, audio 48kHz mono and existing health-probe settings.

M1 -> real process startup plus shared runtime/provider integration; M2 ->
exact retention/stop/hotplug fixtures; M3 -> full serial and recursive tests;
M4 -> visible no-password bounded hardware launch. No unresolved semantic
choice, authority conflict or verification conflict is known.

First action: add and observe the actual executable --with-hid RED, then
implement the frozen seams and continue through regression and launch.
