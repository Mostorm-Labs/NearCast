# AirPlay callback ownership first slice

Current root revision is 7f03a97; UxPlay is pinned at ae5683d. The parent working
tree contains only untracked diagnostic artifacts. The live application runs
from a separate isolated artifact directory and must not be restarted.

RAOP currently copies a single service callback table into all RTP/NTP children.
Every handler and final video flush therefore invokes the same cls. Introduce an
optional factory before raop_init2, store one table in each raop_conn, pass that
table to children, and release it only after their destruction and the final
flush. Keep service-level controls on the service table. Factory admission failure
must clean up the unexposed connection; do not change network admission policy.

The first test uses the real HTTP daemon without Bonjour advertisement, media
decryption or a renderer. It observes two connection callback scopes and actual
close/feedback behavior. These are not two authenticated media senders. Shared
pairing nonce/PIN state, nohold, renderer/global clocks and logical sender grouping
remain work for later AP-U00 slices. Do not silently enlarge this closure.

First incomplete action: add the behavioral test and observe the shared-cls RED;
then implement the factory, regression-test and preserve the local result.
