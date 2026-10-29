# Auto Fit Content layout implementation

Approved user scope: layout categories and an extensible layout engine, preserving Fixed Ratio and adding smooth Auto Fit Content. Baseline GitHub Mostorm-Labs/NearCast at cbe13ea024d7fb1add3348cc1de3170867f103ea. Current tracked source is clean; prior hardware artifacts are preserved.

Current owner: HidConcurrentPresentationRuntime control lane computes GridLayoutEngine geometry; VideoFormatProbe already exposes decodedVideoDisplayAspectRatio before conversion/padding. Target owner remains this product control lane. A pure engine computes target regions; a deterministic controller prepares/debounces/interpolates without touching media clocks. ApplyLayout is the graph-lane publication boundary. Rejected/late branches remain fenced by existing binding/session generations; only successfully applied geometry is published to snapshots. Stop/reset clears pending animation.

ImplementationDesignPreflight: add selectable strategies, bounded state for up to 16 slots, idle observation at 100ms only for Auto Fit Content, at-most-60Hz geometry commands during animation, immutable output canvas. Existing readiness polling stays unchanged for Fixed Ratio. No graph reconstruction, decoder restart or new audio command behavior from layout-only changes. New CLI is explicit --layout-mode fixed-ratio|auto-fit-content on AirPlayUnifiedReceiver, not a normal product default.

First RED: a core test invoking the future engine through a test-side legacy seam must expose 50/50 instead of the hand-derived 74.0625/25.9375 geometry for 1920x1080 + 498x1080. Then test real auto mode separately, keeping the existing fixed-mode regression.

unresolved_semantic_decisions: []
authority_conflict: false
verification_conflict: false
package_scope_conflict: false
