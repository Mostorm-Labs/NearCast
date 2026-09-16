# NC-MSP-03 Implementation Context

Task: Unified HID Capacity-One
Trusted predecessor: NC-MSP-02 P34 PASS at `74d98b77806c087190ed0c0988e977a0d4fea96c`.

Current flow to preserve: the existing HID path carries validated session-clock, audio-discipline, safe-IDR, source-silence recovery, Axent lifecycle/media projection, and LegacySplit behavior. NC-MSP-02 added the non-default UnifiedPresentation product pipelines with separate video/audio GstPipeline base-times on one shared presentation clock.

First incomplete boundary: real HID product ownership has not yet been projected through ReceiverSession/ProtocolMediaAdapter into the Unified SessionVideoBin/SessionAudioBin path.

Implementation target: add the smallest authority-compliant one-session seam that connects existing Axent/HID lifecycle and encoded media to the NC-MSP-02 Unified pipelines, preserving existing timing/recovery ownership. Add explicit LegacySplit vs UnifiedPresentation profile exclusivity for a session generation.

Do not redesign multi-session ownership here. NC-MSP-04 owns concurrent HID sessions/capacity-one cutover. Do not promote Unified to default; Q1 owns that promotion.

Fresh physical W0 may be collected in parallel but is not an implementation blocker. If this implementation materially changes the Legacy comparator path, stop and flag W0 invalidation rather than silently consuming the old baseline.
