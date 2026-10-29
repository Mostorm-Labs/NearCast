# NC-LYT-02

Current entry maps protocol capacity directly to shared runtime presentation capacity.
The runtime already supports 1..16 and FIFO replacement; do not change it. The
protocol wrapper incorrectly restricts core capacity to 1/4/9/16. Generalize only
that range validation. Existing product parser already selects 1/2/4/9/16.
Observe actual runtime capacity, not just parsed configuration. First write and
run failing service/executable tests, then implement and verify before launch.
Preserve the already verified, uncommitted NC-LYT-01 implementation. Network
transport budgets remain separate from the displayed-screen limit. User's later
generic-capacity decision supersedes the earlier proposed test-only override;
no code for that override was implemented. No Gate claim.
