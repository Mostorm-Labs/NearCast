# WebCast share lifecycle

The sender keeps its paired room and media peer when the user stops desktop
capture. Detaching an RTP sender with `replaceTrack(null)` does not guarantee
that GStreamer removes the receive pad; absence of packets is not an explicit
end-of-presentation signal. The receiver must not hold the last private frame
until a network timeout.

The ordered control DataChannel carries:

```json
{"action":"nearcast-share-state","data":{"version":1,"roomId":"room","senderUserId":"sender","receiverUserId":"receiver","revision":"2","sharing":false}}
```

The first channel-open announces false/revision 0. Successful capture and media
offer announce true/1; stopping capture announces false/2; the next share uses
true/3. The same current state is replayed on a replaced control channel.
A session-level `a=x-nearcast-share-state:<revision> <0|1>` SDP attribute
carries the same state on offer renegotiation over DC or WSS, so stopping
sharing is independent of input-channel readiness. The admitted signal route
supplies peer identity; both paths share the same revision fence.
Revision is a canonical decimal uint64 scoped to the admitted media peer, not
the channel. Foreign identities, unknown fields, malformed values, duplicates,
and older revisions are ignored. Legacy senders without this message retain
their previous behavior.

`WebCastSignaling` validates identity and ordering, then emits a product effect.
The host pauses the peer's GStreamer-to-product media ingress, clears buffered
frames, and schedules the provider's presentation reset. A local generation on
copied media prevents a frame already returned by Poll or a concurrent sample
copy from crossing a stop/resume boundary. The provider rejects paused ingress,
clears its pending frames, and closes the owned runtime session on its worker.
It preserves the admitted peer record and serializes a new presentation fence
behind cleanup when sharing resumes. Other senders remain active.

WaitingForSharePeers includes the explicitly stopped peer even though its
cumulative video-buffer counter is nonzero. The waiting projection is retained
through encoded-frame receipt and decoder/compositor priming, and is removed
only when the provider reports an actually presented session. Clearing it on
the first RTP frame created a UI activity gap that hid the receiver window.

Each peer has one minute to select a share after entering the waiting guide,
including after an explicit stop returns it to that guide. A confirmed share
starts media on the existing peer. Senders without the share-state message
can confirm selection by reporting a captured surface or delivering video.
At the deadline the receiver retires the waiting peer through the existing
leave and server kick. The room stays available for new connections.

The branch was created from origin/main 304c9d7 and subsequently fast-forwarded
to codex/touchback-rx-joint-debug 049d17a at the user's request. Share lifecycle
changes were restored over that base, retaining typed input and native error
diagnostics. Recursive submodules match 049d17a (Axent 1be4eb5, runtime 22a2172);
the unpublished protocol snapshot is restored with the repository helper.
WebCastSignalingTest covers source
identity, decimal overflow, revision replay and stale starts. WebCastNativeMediaTest
uses real GStreamer SDP/ICE/DTLS/DataChannel/H264/Opus and a synthetic presentation
sink to verify session removal, waiting projection, late-RTP exclusion and resume
with a new session on the same peer. It also pauses one of two senders and checks
that the other remains presented. This does not replace a desktop RX visual
acceptance run with the matching TX build.

After integration, WebCastSignalingTest, WebCastNativeMediaTest and
WebCastInputPeerTest pass, as do the dependency boundary and whitespace checks.
These are command-line tests; no Windows UI automation is used for integration.

While a WebCast session remains Priming, native diagnostic logging reports
bounded numerical media/branch counters at most once every five seconds. It
records no screen contents, SDP, codes, session IDs or keys. This separates
waiting-for-keyframe, unscheduled ingress, decoder readiness and actual output
without attaching a debugger or pausing a live casting process.
