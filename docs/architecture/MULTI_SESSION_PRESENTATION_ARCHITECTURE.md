# NearCast Multi-Session Presentation Architecture

Status: proposed authority baseline for NR-M0
Last updated: 2026-09-14

## 1. Purpose

NearCast is moving from a single-active-source receiver toward a parameterized multi-session casting runtime. This document freezes the presentation behavior that NR-M0 and later NR0-NR2 must preserve.

The architecture separates:

- ingress capacity;
- connected session lifecycle;
- presentation admission;
- stable presentation slots;
- layout geometry;
- audio focus;
- protocol-specific receiver behavior.

HID, AirPlay, and later WebCast must consume the same presentation semantics. Layout code must not branch on protocol type.

## 2. Capacity model

NearCast software hard limit:

```text
maxIngressSessions = 16
systemMaxPresentationSessions = 16
maxAudibleSessions = 1
```

Product and platform layers may lower the presentation limit:

```text
effectivePresentationCapacity = min(
    systemMaxPresentationSessions,
    platformValidatedPresentationCapacity,
    productConfiguredPresentationCapacity
)
```

Typical product presets may be 1, 2, 4, 9, or 16, but the architecture should accept any value in the range 1..16.

Ingress capacity and presentation capacity are independent. A product may therefore be configured for 16 ingress sessions but only 4 or 9 displayed sessions.

## 3. Core ownership model

```text
Receiver adapters
    -> SessionRegistry
    -> PresentationAdmissionPolicy
    -> PresentationSlotManager
    -> GridLayoutEngine
    -> VideoCompositor / Presentation target

AudioFocusManager owns audible-session selection independently.
SessionRetentionPolicy owns what happens to a displaced session.
```

### SessionRegistry

Owns connected session identity and lifecycle. Session identity is independent from protocol identity.

### PresentationAdmissionPolicy

Decides whether an incoming session is admitted to presentation and, when full, which currently presented session is the victim.

### PresentationSlotManager

Owns stable slot identity and session-to-slot bindings. Replacing a session must not implicitly reorder unaffected slots.

### GridLayoutEngine

Owns geometry only. It consumes the number of active presentation slots and produces deterministic tile rectangles. It must not know whether a slot contains HID, AirPlay, or WebCast.

### SessionRetentionPolicy

Controls whether a session displaced from presentation is disconnected or retained as standby.

## 4. Frozen presentation behavior

### Principle A: adaptive layout while below capacity

While the number of presented sessions is below `effectivePresentationCapacity`, layout may be recomputed when a session joins or leaves.

Grid dimensions are derived from the current presented count `N`:

```text
columns = ceil(sqrt(N))
rows = ceil(N / columns)
```

Rows are filled in row-major order. If the final row is incomplete, the complete group of tiles in the final row must be horizontally centered. Tile size remains uniform within the layout; an incomplete final-row tile must not expand merely to fill empty space.

Examples:

```text
N=3
[A] [B]
   [C]

N=5
[A] [B] [C]
   [D] [E]

N=7
[A] [B] [C]
[D] [E] [F]
   [G]

N=8
[A] [B] [C]
[D] [E] [F]
   [G] [H]
```

This rule applies uniformly up to 16 presentations.

### Principle B: stable slots once capacity is full

When the presentation count has reached `effectivePresentationCapacity`, the grid geometry is considered full and stable. A newly admitted session must not cause unaffected sessions to move.

The default admission policy is newest-wins with FIFO victim selection:

1. choose the currently presented session with the oldest presentation admission sequence;
2. identify its current presentation slot;
3. replace only that slot binding with the incoming session;
4. preserve all other slot bindings and geometry.

Example with capacity 4:

```text
Before:
[A] [B]
[C] [D]

E joins, A is oldest:
[E] [B]
[C] [D]

F joins, B is now oldest:
[E] [F]
[C] [D]
```

The implementation must not turn the presentation set into `[B,C,D,E]` and then reflow all tiles. FIFO decides the victim, not the new physical ordering of unaffected slots.

## 5. Session retention policy

NearCast default product behavior is:

```text
presentationOverflowPolicy = disconnect-oldest
```

After an incoming session has replaced the FIFO victim in its existing slot, the displaced session should be terminated and its transport/media resources released.

This reflects the primary product semantics: a connection that is no longer displayed normally provides no product value and should not continue consuming receiver resources.

The architecture must nevertheless preserve optional policies:

```text
disconnect-oldest   # default
keep-standby        # retain displaced ingress session but stop presentation
a reject-new policy may be added where a product requires a fixed occupied wall
```

Retention policy is separate from admission and slot replacement so products can change it without changing layout logic.

## 6. Replacement handoff

Where the protocol and resource budget permit, replacement should avoid unnecessary visible gaps:

```text
incoming session accepted
    -> minimal session/media initialization
    -> select FIFO victim
    -> bind incoming session to victim slot
    -> terminate victim according to retention policy
```

The architecture must not depend on temporarily exceeding the 16-session ingress hard limit. If all 16 ingress slots are occupied and another session must be accepted, the implementation may need to terminate the selected victim before completing acceptance of the new session.

## 7. Audio behavior

Video presentation capacity and audio capacity are independent.

```text
maxAudibleSessions = 1
```

Audio focus must be represented explicitly rather than inferred from slot index or protocol. Future policy may choose focused, selected, newest, or externally commanded audio, but simultaneous presentation does not imply simultaneous playback of all audio streams.

## 8. Required invariants

1. Maximum ingress session count is 16.
2. Presentation capacity is parameterized and independent from ingress capacity.
3. Layout logic is protocol-neutral.
4. The incomplete final row is always horizontally centered.
5. Below capacity, a join/leave may recompute layout geometry.
6. At full capacity, a new session replaces the FIFO victim in-place.
7. Unaffected full-capacity slots never move because another session joined.
8. Displaced sessions default to disconnect, but retention is configurable.
9. One session failure, teardown, or decoder recovery must not reset unrelated sessions.
10. Audio focus is independent and limited to one audible session by default.

## 9. Relationship to current code

The current `CastSourceCoordinator` encodes a single active HID-or-AirPlay source and therefore cannot remain the long-term authority for NR-M0. Its privacy/preemption intent should be preserved where relevant, but multi-session ownership must move toward generic session, admission, slot, retention, and audio-focus modules.

The current HID `MediaCore` / `MediaRenderHost` path remains valuable implementation infrastructure, but per-session lifecycle and shared presentation/composition ownership must be designed explicitly before expanding concurrency.

AirPlay currently owns a separate UxPlay runtime/window path. NR1 will converge this onto the same presentation model after NR-M0 and NR0 establish the multi-session semantics.
