# NC-AUD-01

Repository: github Mostorm-Labs/NearCast. Preserve validated mixed snapshot
6a556d5bfdb16889cab1ccafee875e14c2c42194 and native snapshot
a681cc90fc7ea6a48e96609eddead3bdade85a8e; worktree contains user-owned deltas.
Current actual root HEAD cbe13ea024d7fb1add3348cc1de3170867f103ea is the anchor.

Runtime currently holds sticky audioFocus and invokes SingleFocus with capacity 1.
Target: a pure engine reconciles presented membership, serializes intent changes,
then the runtime filters ready branches and commits participation on the existing
graph lane. A failed graph apply must not claim an effective audible set. Graph
recovery preserves gains/selection and must not become a new presentation.
No provider or layout owner gains audio-policy authority. First execute old CLI
RED, then semantic and real Windows tests before each production slice.
