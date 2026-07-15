# NearCast repository guidance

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
