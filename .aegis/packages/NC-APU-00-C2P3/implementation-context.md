# C2P3 random-password discovery parity

## User authorization

The user confirmed the correctly named iPhone password dialog appeared while
this service emitted no password-required event, then explicitly approved:
"修正随机密码的广播声明，补齐发现、握手、生成、写文件的回归，再验证手机；密码校验本身仍保留。进行下一步吧".

## Frozen scope and design preflight

Parent c56d89dd296152b174ae3744ae79f8321ae2b431 and UxPlay
bf62df0506b794449b365bc90027851a55833416 are the trusted code baseline.
The service passes discovery mode 2 (fixed password) and sets feature 27,
whereas this UxPlay's bare -pw passes mode 3 and clears feature 27. Correct
only the random-password discovery profile to that existing reference.
Do not weaken native Digest/pair-verify, change pending ownership, enable
HTTP global controls/HLS, or change no-password and Legacy presentation.

R1 observes actual DNSServiceRegister TXT payloads plus real GET /info.
The test-only registration DLL forwards TXT building to the real Bonjour
library and replaces only external LAN publication with captured metadata.
R2 launches the actual probe executable with that DLL, real sockets/crypto,
private PEM/display files, checks 401 before code input, persistent displayed
code across same verified peer TCP reconnect, wrong/replayed rejection,
successful admission and code clearing on consumption/exit. It never records
operator passwords, does not advertise test fixtures to the LAN, and cannot
prove Apple UI behavior. R3 requires Windows full build/CTest, boundary/diff,
independent recursive exact-source validation and one bounded hardware launch.

Existing C2P2 and NTP repairs remain preserved. Historical packages are not
rewritten; this corrects their discovery verification omission under fresh
user authorization. First action: RED against the actual baseline probe.
Unresolved semantic decisions: none; authority/scope/verification conflicts:
none. Physical Apple interoperability is a corroborative follow-up, never
inferred from synthetic peers or the discovery profile alone.
