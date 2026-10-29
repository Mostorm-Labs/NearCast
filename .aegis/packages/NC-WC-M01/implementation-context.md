# Native WebCast media

Preserve verified baseline 871885793216e023c818a6b89f28f9cc4f459edf and native
snapshot a681cc90fc7ea6a48e96609eddead3bdade85a8e. Actual branch/index remain
unchanged. The installed GStreamer 1.28.4 SDK includes webrtcbin, nice, SCTP,
DTLS, H264 depay/parser and Opus depay/decoder. WinHTTP and the serial signaling
model are already verified, not to be replaced with Electron or a new backend.

New helper owns one private pipeline per peer. Promise/ICE/DC callbacks queue
bounded events; appsink callbacks copy bounded media only. The owner polls and
advances SDP transactions, never blocks a GStreamer callback waiting for SDP.
Each callback is fenced by peer lifetime and negotiation generation. Peer
retirement seals ingress immediately; owned cleanup joins before shared output
stops. New media is admitted only through the existing shared MediaReady policy.

Receiver video outputs AnnexB H264 AU, audio outputs explicit 48kHz stereo
S16LE PCM. gst_segment_to_running_time after RTP/RTCP recovery is an explicit
RecoveredSessionTime, not raw RTP, product PTS or NTP. First target compensates
the already elapsed helper/queue duration from the existing product lead, so a
second full jitter/playout budget is not added. Old timing bases stay unchanged.

The mixed host owns one signaling state machine and one product runtime;
network events are queued without runtime calls, restored gates WSS signaling,
P2P peers survive transient WSS loss, and exact retention dispatch reaches the
owning protocol. Private rotating code display is separate from public traces.
Local native senders use generated media, not desktop/microphone capture.
After engineering checks start one visible capacity-2 30-minute user test;
report actual browser picture/audio as pending, not as a synthetic-test fact.
