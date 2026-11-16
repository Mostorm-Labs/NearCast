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

## Native LAN journey (2026-10-30 implementation)

The Tauri sender discovers the receiver's single `_nearcast._tcp.local.`
service. WebCast, `code-display-v1` and `touchback-v1` are capabilities of that
product service; there is no separate `_webcast._tcp` registration. Discovery
is neither admission nor touchback authorization. A user selects a receiver,
requests its current code on the physical display, reads it and enters it
manually before the existing join and screen-selection flow.

The root WebCast host owns one local HTTPS/DNS-SD backend and a local receiver
room even while cloud signaling is healthy. Independent local/cloud rooms and
codes coexist; discovery never chooses a backend on behalf of every sender.
Legacy v1 code-display requests retain the cloud-first/default behavior.
See [explicit signaling selection](LOCAL_SIGNALING_SELECTION.md) for the v2
request, runtime fencing and local-only/cloud-only native TX setting.

The HTTP worker validates the selected device ID, JSON types/fields, version,
1 KiB body limit and source rate limit, then enters the existing bounded product
owner queue. That owner reads the current selected backend's code and requests
an independent, non-activating WebCast prompt for 15 seconds. It does not open
the media window. Code retirement and shutdown withdraw the prompt; the current
AirPlay authentication prompt has priority. No code appears in DNS-SD TXT,
HTTP acknowledgements, native window titles or ordinary observations.

Detailed request/response fields, capability meanings, interface selection,
DNS-SD cache lifetime and TLS trust limits are specified in the
[LAN discovery design](../superpowers/specs/2026-10-30-nearcast-webcast-mdns-code-display-design.md).
The user selected an explicit first-device trust journey: observe the TLS public
key, request only `/nearcast/trust-display` over a connection verifying that
candidate key, compare the full SPKI SHA256 against the receiver's independent
60-second prompt, then save trust by device ID. Code display remains disabled
until confirmation. Changed keys require a new physical comparison. A pinned
fixture does not establish first-run product usability; the sender confirmation
UI and physical acceptance still need verification.

## Browser and cloud scope

An ordinary browser does not expose arbitrary mDNS discovery. The native Tauri
bridge supplies LAN device results; a cloud-only website would still need a
scoped device directory or an authorized local gateway. A shared public IP
cannot establish room membership, and a cloud page must not silently scan LAN
address ranges. Cloud directory registration and AXTP controller display-code
operations remain future contracts; this implementation allocates no AXTP
method IDs and does not overload join or `cast.setWindowState`.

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
