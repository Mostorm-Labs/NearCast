# NC-UI-R01

Preserve validated baseline f31f89e4b34e7f14bda43bbe3eb5b2e3f057b5f7,
including HID source restart readmission. The old hardware trace first closes
a protocol session at the planned 600-second boundary and takes another 18
seconds to close its peer. It does not prove network loss or a button-caused
crash. The entrypoint stops refreshing controls before blocking service.stop,
but leaves the UI thread and its stale hit regions active until graph stop.

First reproduce actual gaps with real production WebView/Win32 tests: detached
controls must not issue commands; WM_CLOSE must clear interaction while the
video HWND remains valid. Add a one-way shutdown seal used by window close,
WebView failure and normal entrypoint teardown. Prune withdrawn queued targets
and validate current binding membership before local dispatch. Backend exact
generation fencing remains authoritative. Do not infer disconnect from video
or audio inactivity, change lifecycle policy, or destroy the HWND before the
media runtime has stopped. A surviving view remains interactive on withdrawal.

After local and independently clean recursive verification, launch one visible
600-second mixed capacity-2 auto-fit-content no-password hardware test. Clearly
distinguish test timeout from crash and leave physical acceptance unclaimed.
