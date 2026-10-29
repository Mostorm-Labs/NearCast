# Pairing display and WebCast discovery

## Authority and implementation boundary

The latest 2026-10-21 product request uses one revealable top strip. Its
normal contents are the selected WebCast backend's current code/status only;
there is no idle AirPlay column or local sender URL in this strip. Mouse/touch
activity and incoming media/pre-share activity reveal it. Close still hides;
minimize and background reception keep their existing meanings.

A pending AirPlay challenge temporarily replaces all WebCast strip contents
with “AirPlay 投屏密码” and the current private digits. When the main window is
visible, the strip stays revealed until that challenge is retired. When hidden
or minimized, an independent top-center, non-activating AirPlay-only prompt
uses the same copy, 56-DIP height, 11-DIP label and 24-DIP code, with a narrower
maximum width of 360 DIP. Multiple pending requests use bounded horizontal
entries. Raising the main window transfers the request to its strip; there is
never a duplicate popup. Completion, failure, cancellation, timeout and shutdown
withdraw private text; WebCast contents are then restored in the main strip.
Authentication alone cannot open/restore the presentation window.

Native DWM/classic non-client painting stays disabled. Codes and window buttons
share one continuous WebView background without separate tiles. The current
window buttons are retained; changing their product placement is a separate
UX decision, not part of this auth-display fix.

NearCast owns these UI decisions. The protocol owner distinguishes the initial
pre-verification SRP pairing PIN from the later verified-peer, per-casting
Digest password. Both deliver private, bounded challenge identities to the
same UI projection. Pairing control accepts POST /pair-pin-start and
/pair-setup-pin over RTSP or HTTP; this narrow HTTP exception does not enable
HLS or global legacy controls. A pairing PIN belongs to its exact SRP transport
and is retired on completion/failure, transport close, timeout or shutdown.
It cannot grant media admission, authorize a claimed device identity or replace
the existing verified-peer Digest requirement. Expiry is checked on every
pair-setup-pin request. Verified-peer Digest reconnect semantics remain unchanged.
The formal App and engineering receiver use the same projection. Passwords are
absent from native window titles, ordinary control/backend observations and
persistent settings. No actual screenshot/credential is copied as evidence.

The prior SETUP-only loopback fixture did not exercise initial PIN pairing.
The user reported no real-device prompt despite that fixture passing. New
fixtures therefore cover the PIN path and HTTP admission boundary explicitly;
a loopback pass still does not establish Apple-device acceptance.

## Current WebCast bootstrap

Implementation reality: `LocalWebCastSignaling` accepts a sender `join` only
after validating the current room's `pairCode`; the sender page asks for that
code before connecting. The cloud integration also joins by code. A waiting
peer is therefore evidence of a prior successful join, not a way to request an
unknown code. Pretending a failed/empty-code join is an admission or a discovery
event would change access semantics and cannot solve target selection.

## Proposed web journey (not implemented wire behavior)

Recommended flow: open the WebCast website → find screens → select the named
screen → click “show code on this screen” → read its temporary WebCast prompt →
enter the code → use the existing join and user-gesture screen-selection flow.
Before target selection the website needs no casting code or receiver IP from
the person, but it still needs an authorized discovery source. With literally
no discovery source, target identifier, room/account context or known address,
it cannot determine which of multiple screens a person intends.

Cloud mode should supply a scoped device directory, separate from room
membership. Receivers register a display name, opaque discovery ID, lease and
display-request capability through their authenticated backend connection.
Only an authorized room/organization/discovery scope can enumerate those
records. A shared public IP alone is insufficient proof of room membership.
Directory entries and display acknowledgements never contain a pairing code.

Offline mode needs a local discovery gateway/known room landing address that
the browser can reach, or an optional native discovery bridge. The browser
cannot be assumed to expose arbitrary mDNS/UDP discovery. Registering a DNS-SD
service on the receiver alone does not create a cross-browser device picker.
Local HTTPS trust and browser network permission must be handled explicitly;
a cloud page must not silently scan address ranges or assume localhost is the
receiver on another computer.

## Ownership and request lifetime

The following are proposed capabilities, not adopted AXTP IDs or messages:

- Web/backend: scoped discovery, target selection, bounded display request and
  acknowledgement. Return dispatched/displayed/offline/expired, without codes.
- WebCast signaling owner: authenticate the route to the selected receiver,
  bind to current backend/room epoch, reject stale or unsupported requests.
- NearCast presentation owner: reveal the existing strip if visible; otherwise
  display a separate WebCast-only prompt for a suggested 15 seconds. It must
  not reuse the AirPlay-only background prompt or open the media window.
- Existing room owner: retain code rotation and join authorization. Displaying
  a code grants no room membership, media slot, audio permission or capacity.

Suggested request identity is an opaque request ID plus receiver/backend epoch
and expiry. The receiver coalesces repeats, bounds queue/TTL, applies per-sender
and per-screen cooldowns and never replays a display request after reconnect.
Backend switch, room/code retirement and shutdown clear the old private text.
The UI obtains the live code from its existing private owner at render time;
it does not cache or return the code to a pre-join web client. A code rotated
during the display lease updates in place; a request to an obsolete epoch is
expired rather than redirected to a different screen/backend.

Implementation requires corresponding cloud backend/sender changes and a
capability-negotiated local signaling extension. If AXTP controllers also need
this operation, adopt its contract in AXTP first and consume it through Axent;
do not overload `cast.setWindowState`, backend-state events or existing join.
Legacy senders retain code-entry join. Unsupported servers hide the discovery
action and preserve that route. This proposal makes no new wire claims.

## Verification boundary

UI tests cover actual WebView DOM/native hit regions, continuous strip/background, auth replacement/restoration,
mouse/touch reveal, fade, challenge withdrawal, non-activation, minimize/raise,
shutdown and late callbacks using synthetic values. They do not establish
real-device password acceptance or continuous media/audio quality. Future web
discovery needs end-to-end cloud/local tests for wrong target, stale epoch,
request flood, cancel, code rotation, backend switch and unsupported servers.

Browser references (checked 2026-10-21):
[Local network access](https://developer.mozilla.org/en-US/docs/Web/Security/Defenses/Local_network_access),
[Local network access explainer](https://github.com/WICG/local-network-access/blob/main/explainer.md).
Permission for requests to local addresses is not a device-discovery API.
