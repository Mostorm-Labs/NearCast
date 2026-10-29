# HTTP service-worker lifetime closure

This P31 package repairs the HTTP scope omitted by C1R, preserves the historical
packages and accepted media-worker changes, and uses parent 87aff6a / child
ddd7477 as the continuation cursor. It is not a P33 finish-line extension.

Complete native worker inventory in lib: httpd, audio RTP, mirror, NTP. The last
three now join outstanding workers. HTTP still clears running before its final
logger callback and skips join in that state. raop_destroy subsequently frees
service/logger. The native HTTP stop API has no internal self-stop call site;
RAOP's deferred control callback removes connections, not the HTTP worker.

First action: real-worker RED test before production mutation. Use the existing
deferred callback/socket lookup seam for test-owned socket fault, not private
struct offsets. Separately compile real httpd.c in a test-only C translation
unit to inject thread/listen failures, leaving all production headers unchanged
except lifecycle documentation. No runtime testing flag or platform wrapper edit.

Serialized owner semantics remain. Current CLI callers already ignore startup
errors, including bind/listen failures; redesigning that CLI is outside this
lower-level lifetime task and is not inferred complete for the future service.
Protocol renderer/global state, sender/admission/auth isolation remain AP-U00.
