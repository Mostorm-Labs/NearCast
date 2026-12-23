# NearCast repository guidance

## Remote Windows development

For any Windows display accessed from another computer via SSH, SCP or SFTP,
start with [the NearCast remote development runbook](docs/WINDOWS_REMOTE_DEV.md).
Use the [reviewed axfoundation tools pin](scripts/remote-dev/axfoundation.lock.json)
from this checkout to initialize the host. On connection and reconnection,
verify the host, account and registered root, then read the device's `AGENTS.md`.
Use the registered task checkout and build lane. Obtain workspace and deployment
leases through axfoundation and use its device-wide foreground lease for an
authorized switch. Verify the current NearCast casting state before switching.

## Product and build rules

Before changing NearCast, read [the product layer boundaries](docs/architecture/LAYER_BOUNDARIES.md).

NearCast is a product host. Its dependency direction is:

```text
NearCast product host -> Axent protocol bus -> cpp-runtime
```

NearCast owns product policy and presentation: `cast.*` handlers, AirPlay
integration, source arbitration and privacy, install/run tooling, HID overlay,
MediaCore, decoding, rendering and user-facing diagnostics.

Production code must use AXTP through Axent contracts, adapters and providers.
Do not include cpp-runtime generated IDs, error headers, broker/endpoint/SDK
headers, or concrete runtime transport targets from NearCast production code.
The only exceptions are explicitly named legacy characterization targets while
they are being retired. Do not put product names, product handlers, retry or
privacy policy into Axent Core. Do not change wire behavior or media/HID retry
semantics while making an ownership-only change.

Before submitting a change, run the affected Windows target/test, the boundary
check, `git diff --check`, and a clean recursive checkout validation.

Product versions use `X.Y.Z.Build`. `build-version.json` owns the logical
version and last allocated build count. Building the `nearcast` application
increments and writes the count before compilation; configure and test-only
targets do not increment it. Failed builds retain their count. Trusted CI
reserves the same counter on a separate `build-counter` metadata branch and
passes the exact reserved version; GitHub workflow run numbers are not versions.
Keep the 65535 Windows field limit and never reset counts on a logical version
change. See docs/VERSIONING.md. This product rule does not belong in Axent Core.
