# NC-AP-D01

Runtime already emits generation-fenced RetentionAction::Disconnect on FIFO displacement.
The explicit AirPlay entry never consumes it; the provider accepts old media and no
service-scoped close API exists. Native httpd owns connection destruction/child joins.
Prepare an exact service close latch, synchronously shutdown only the matching control
socket using a protected registry, then let HTTP owner perform normal destruction.
Never hold the registry mutex while joining/callback destruction. This also unblocks a
partial prefix read. Provider retires/fences input before close; lifecycle callbacks
remain once-only. Owner drains retention and dispatches to provider/service, not an
unrelated protocol consumer. Current hardware PID232560 remains untouched.
