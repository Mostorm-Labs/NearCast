# NearCast log retention design

## Intent
Keep diagnostic logging useful without accumulating unbounded `nearcast-*.log` files after repeated launches. The receiver must remain startable even when cleanup cannot inspect or delete a file.

## Goals
- Run one bounded cleanup pass during file logging initialization.
- Retain logs from the last 7 days, at most 100 files, and at most 100 MiB where deletion is safe.
- Never delete a log belonging to a currently running NearCast process.
- Preserve current startup logging, size-based rotation, upload discovery, and legacy log names.

## Non-goals
- No user-facing settings or control-plane protocol in this change.
- No deletion of non-NearCast files, logs outside the known NearCast directories, or current process logs.
- No background cleanup thread or periodic filesystem scan.

## Approach
Cleanup runs once before opening the new process log in each known NearCast log directory. It enumerates only `nearcast-*.log`, skips files whose encoded process ID is still running, deletes safe files older than 7 days, then deletes oldest safe files until the file-count and byte limits are met. Existing 10 MiB segment rotation remains unchanged. Cleanup errors are ignored for startup and surfaced only through debugger output.

## Defaults
`retentionDays=7`, `retentionFiles=100`, `retentionBytes=100 MiB`. Test-only options can override these values.

The cleanup is part of file logging initialization and runs before the new
process file is opened. It only considers `nearcast-*.log` files in the
executable directory, the NearCast local-app-data log directory, and the
temporary log directory. Files whose filename contains a live process ID are
protected, as are files that cannot be deleted. The current log remains
protected for the entire process lifetime. The existing diagnostic uploader
continues to discover the retained files using the same filename pattern.

## Verification
Add deterministic log tests for age, count/size limits, active-process protection, and the existing rotation behavior; run the Windows log target and boundary checks.
