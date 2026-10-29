# C1 worker-teardown closure correction

Accepted baseline: parent 80904f8d77eb6107d4176a60976350d1e9f6d97c,
UxPlay e8fe7609681974751890f16195091736535f8e10. The C1 seam is retained.
This corrects the omitted worker scope once at P31; it does not supersede the
AirPlay product design or declare AP-U00 complete.

All three workers set running false before returning. Stop currently skips join
in that state. Mirror invokes final callbacks afterwards, and unsupported codec
also calls stop on its own worker. External lifecycle calls belong to the
serialized connection owner; synchronous callback destruction is unsupported.

First incomplete action: reproduce premature destroy with a real mirror worker
and a test-owned final callback barrier, before mutating production files. Then
join any outstanding worker independently of running, remove internal self-join,
and check start rollback. No platform thread abstraction change is needed.
No product factory enablement, service/admission work or live app restart here.
