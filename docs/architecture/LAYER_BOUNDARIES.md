# NearCast / Axent / cpp-runtime layer boundaries

Read this document before changing NearCast code. The ownership direction is:

```text
NearCast Product Host
  -> Axent contracts, sessions, leases and adapters/providers
  -> cpp-runtime wire, schema, RPC, session and ITransport
```

## NearCast owns

- Product `cast.*` handlers, status aggregation and ControlPlane presentation.
- AirPlay/UxPlay integration, source arbitration, privacy and stop latches.
- HID product behavior, MediaCore, encoded-media DTOs, H.264/AAC assembly,
  key/config inference, sequence-wrap handling, decoding, rendering and UI.
- Installation, startup/restart/stop scripts, release packaging and overlays.

NearCast production code may depend on Axent public contracts and targets. It
must not directly include cpp-runtime headers or generated IDs/error codes, and
must not link cpp-runtime or concrete HID/TCP/WebSocket runtime targets. Legacy
7010 characterization targets are the only temporary exception and are kept
behind their explicit opt-in switch.

## Axent owns

Axent is the extensible protocol bus. It owns JSON-free control/media/device
contracts, device/session/maintenance leases, AXTP/AXDP/TEA adapters, concrete
transport providers, control endpoints, firmware services and `axtpctl`.

Axent public headers must not expose `axtp::*` or cpp-runtime headers. Axent
Core must not contain NearCast product names, `cast.*` handlers, UI, privacy or
product retry policy. Runtime types may appear only in private adapter/provider
implementation details.

## cpp-runtime owns

cpp-runtime owns AXTP wire and frame codecs, locked/generated schema facts,
protocol RPC/session mechanics, SDK helpers and the abstract `ITransport`
contract. It does not own concrete transports, Host/media/firmware profiles,
Axent contracts or product behavior, and it must never depend on Axent or
NearCast. Its only repository-owned third-party dependency is the pinned JSON
library.

## Change placement rule

Put a reusable device-facing capability in an Axent contract, adapter, provider
or service. Put protocol facts and mechanics in cpp-runtime. Put product policy,
rendering and operational tooling in NearCast. An ownership-only migration must
preserve AXTP wire compatibility, media lifecycle ordering, retry/backoff,
preemption, privacy and decoding behavior.

Related documents:

- [Axent boundaries](../../third_party/axent/docs/architecture/LAYER_BOUNDARIES.md)
- [cpp-runtime boundaries](../../third_party/axent/third_party/axtp-cpp-runtime/docs/LAYER_BOUNDARIES.md)
