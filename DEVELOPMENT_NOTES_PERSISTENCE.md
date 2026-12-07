# AIM Toolkit – Persistence and Synchronization Improvements

## Target and status

- Target OS: Windows 10 x64.
- Source baseline: the AIM Toolkit source archive supplied for this work, with the previously prepared monitoring/telemetry increment retained.
- Build toolchain specified by the source README: MinGW-w64 16.0.1 x64.
- Build command: run `comp_all.bat` from the source root after installing the required toolchain and placing it where the batch files expect it.
- Packaging command: `make_release.bat`, after adding the separately distributed Arsenal driver files, `aim_cli.exe`, `aim_ll.exe`, `aimapi.dll`, and x64 7-Zip as described by the original README.

**Verification status:** source-level consistency checks and archive/patch checks passed in this environment. A Windows build and runtime tests were not performed because the Windows-targeting MinGW-w64 compiler, Windows SDK headers/libraries, Arsenal driver package, and Windows runtime are unavailable here. Do not treat this package as a tested installer.

## Files changed in this increment

### `AIMtk-svc/AIMtk-svc.c`

- Added synchronization modes for shutdown, manual, periodic, and suspend notifications.
- Added a per-profile `SyncFlags` bit (`0x10`) for best-effort synchronization on `PBT_APMSUSPEND`. The helper service advertises `SERVICE_ACCEPT_POWEREVENT`; its `HandlerEx` callback queues a request to a dedicated worker and returns promptly, following [Microsoft's service-handler guidance](https://learn.microsoft.com/en-us/windows/win32/api/winsvc/nc-winsvc-lphandler_function_ex).
- Suspend passes use a nonblocking synchronization-mutex acquisition, skip profiles without the suspend flag, skip destructive pruning, and stop starting new traversal/file-copy operations after a 1.2-second budget. Regular files are copied to temporary siblings and committed only after copy completion and `FlushFileBuffers`; a timed-out in-progress file is not installed over the existing destination.
- The 1.2-second budget is a worker-side traversal target, not a hard I/O deadline or a guarantee that synchronization finishes before the power transition. Microsoft says `HandlerEx` should return promptly rather than perform lengthy work, so the service does not wait for its worker in the control callback. Windows documents approximately two seconds for `PBT_APMSUSPEND` handling, but it does not promise to wait for a service's queued worker; the worker may be suspended mid-run and continue after resume. The service also queues a pass on `PBT_APMRESUMECRITICAL`, covering the critical-suspend path where no pre-suspend notification was delivered. A synchronous filesystem, image-mount, or driver operation can itself block beyond the worker budget, and abrupt power loss still provides no recovery notification. The feature does not veto sleep and is not a durability guarantee. Use manual or periodic synchronization for large datasets.
- Added a named mutex (`Global\\AIMtkSyncMutex`) to serialize manual, periodic, and shutdown synchronization.
- Added periodic synchronization at configurable intervals of 5, 15, 30, or 60 minutes. The service checks once per minute; a failed periodic run can therefore be retried on a subsequent minute tick rather than waiting for the full interval again.
- Kept shutdown synchronization as a separate policy. Only profiles with the shutdown flag are processed at shutdown.
- Added per-disk registry status values. For the selected drive, values are unprefixed; numbered mount-point profiles use a `<digit>_` prefix:
  - `SyncStatus` (DWORD: 1 running, 2 success, 3 failed)
  - `SyncInterrupted` (DWORD)
  - `SyncLastAttempt` (QWORD FILETIME UTC ticks)
  - `SyncLastSuccess` (QWORD FILETIME UTC ticks)
  - `SyncLastDurationMs` (QWORD)
  - `SyncFilesCopied`, `SyncBytesCopied`, `SyncFilesDeleted` (QWORD)
  - `SyncErrorCount`, `SyncLastError` (DWORD)
- Added interrupted-run detection on service startup and during periodic checks. The service uses the same mutex before marking a stale `RUNNING` record failed, preventing it from misclassifying a currently active manual or periodic operation.
- Propagated synchronization failures to the manual command's process exit code and to per-disk status.
- Fixed the `BackupWrite` context cleanup to abort/finalize `write_context`, rather than the read context.
- Made file-copy operations return success/failure and record traversal, copy, delete, and image-unmount errors.
- Writes regular files to unique temporary sibling files, flushes them, then replaces the destination using `MoveFileExW` with replace/write-through flags. The previous destination remains in place until the replacement is ready.
- Checks the source file's size and last-write/change timestamps before commit. For Archive-attribute mode, it clears the source Archive bit only after a successful copy and a second stability check.
- Counts bytes from the BackupWrite stream, including streams/metadata handled by BackupRead/BackupWrite; this is not necessarily the same as the main data-stream length.
- Uses best-effort cleanup for a temporary file if an operation fails. An abrupt process termination or power loss can leave a `.~aimtk-sync-...tmp` sibling behind; no broad automatic orphan purge is performed.
- The deletion scanner treats access-denied and other unexpected source-query failures as unknown state: it records the error and preserves the corresponding destination entry. Only explicit file/path-not-found results are treated as proof that a destination entry is stale.

### `RamDiskUI/RamDiskUI.c`

- Added a per-profile Data-tab checkbox for best-effort sync on sleep/hibernation, stored in `SyncFlags` bit `0x10`.
- Added `SyncInterval` to the set of profile-persisted synchronization settings.
- Added the periodic interval selector and synchronization status display to the Data tab.
- Displays status, last error, interruption warning, last successful run, files copied, and bytes copied. Status is refreshed while the Data tab is active.
- Resolves status values for the selected drive or numbered mount-point profile.
- Checks errors while copying profile registry values and warns if profile settings could not be completely saved.
- Includes manual-only synchronization profiles when copying synchronization settings.
- Starts/configures the helper service when shutdown synchronization, suspend-time synchronization, or periodic synchronization is enabled. Manual-only synchronization can run directly and does not require the service to remain installed.
- Sets the helper service preshutdown timeout to one hour for both newly created and existing service installations.
- Reports a nonzero manual synchronization process exit code to the user.

### `RamDiskUI/resource.h` and `RamDiskUI/resource.rc`

- Added the suspend-sync checkbox resource ID, periodic interval combo-box resource ID, and synchronization status control.
- Expanded the Data tab to include the sleep/hibernate option, interval selection, and status text.
- Retained the Monitoring tab and telemetry controls from the previous increment.

## Synchronization semantics and limitations

1. The updates provide **per-file atomic replacement**, not a whole-directory or whole-image transaction. If a run fails halfway through, previously completed file replacements remain committed.
2. When the existing “delete removed data” and Archive-related flags are both enabled, the service performs the copy traversal first and runs the deletion/pruning scan only if that disk's full copy traversal completed without recorded errors. A failed copy therefore leaves destination-only entries untouched. During pruning, unexpected source-query failures (including access denied) are treated as unknown state; the corresponding destination entry is preserved and the sync is reported as failed. Only explicit file/path-not-found results authorize deletion. During copy traversal, if a destination child directory is a reparse point while the matching source entry is an ordinary directory, the service records `ERROR_CANT_ACCESS_FILE` and skips that subtree rather than following the destination junction/symlink. Unexpected destination attribute-query failures also stop traversal at that entry. This prevents recursive writes outside the configured destination subtree through a stale or unexpected child reparse point. The explicitly configured destination root itself is not subject to this child-entry guard and may intentionally be a mount point or junction. This is not a whole-directory transaction: successful per-file replacements completed before a later copy error remain committed, and a failure during the pruning pass can still leave a partial deletion set. Back up important data before enabling deletion synchronization.
3. Archive-attribute incremental synchronization is file-level. It is not block-level, sector-level, or a transactional differencing-image format.
4. Periodic synchronization is a scheduled full traversal that uses the existing Archive-attribute option when enabled. It does not implement journal-based change tracking.
5. The Data tab can queue best-effort synchronization when the system is about to sleep/hibernate. The service handles `SERVICE_CONTROL_POWEREVENT` / `PBT_APMSUSPEND` and signals a dedicated worker; `HandlerEx` returns promptly as recommended by Microsoft. The worker uses a 1.2-second traversal budget and does not veto sleep. Because Windows need not wait for that worker, it may be suspended during the transition and continue after resume. The service also queues a pass on `PBT_APMRESUMECRITICAL` when Windows reports a critical suspend that had no pre-suspend notification. Abrupt power loss cannot be recovered this way. Individual filesystem or driver calls cannot be preempted by the budget. The older `PBT_APMQUERYSUSPEND` veto mechanism is unsupported beginning with Windows Vista. Use manual or periodic sync for large datasets; suspend sync is only a last-chance best effort.
6. The service can identify an operation that was left in `RUNNING` state, but it cannot infer whether the last individual destination file was fully durable if power was lost during storage-device/controller caching. `FlushFileBuffers` and write-through replacement reduce, but do not eliminate, hardware-level risks.
7. An orphan temporary sibling can remain after an abrupt termination. The code deliberately avoids deleting arbitrary files that merely resemble temporary files.
8. `SyncFilesDeleted` counts deleted files and directory entries, not files alone.
9. Existing Fast Startup limitations still apply; the original warning should be retained.
10. The service brackets each synchronization status update with an odd/even `SyncGeneration` DWORD. The CLI accepts a new-format status record only when it reads the same even generation before and after all fields; it retries changing/odd generations and reports an unstable record as unavailable. Service write helpers now propagate registry errors to the service's overall result, and an interrupted update leaves the generation odd so the next service recovery pass can mark the profile failed and close the generation. This remains best-effort: if the initial odd-marker write itself fails, no persistent marker can describe that write failure. Legacy status records without a generation marker remain readable but are reported by the CLI as unverified.
11. The existing per-volume identity check remains in place before synchronization starts.
12. `SyncExcluded` is a bounded `REG_SZ` list with one relative path per line. The service accepts CRLF, LF, or CR separators (including values imported by the CLI); missing values mean no exclusions. A truncated, unterminated, embedded-NUL, or non-string value fails that profile's sync before copying or pruning, rather than silently applying a partial exclusion list.
13. The service reads optional `SyncFlags` and `SyncInterval` settings only from exact four-byte `REG_DWORD` values. Missing values default to zero for compatibility with older profiles. `SyncFlags` accepts only the assigned mask `0x00`–`0x1F`; `SyncInterval` accepts only 0, 5, 15, 30, or 60. A wrong registry type, truncated/oversized value, unknown flag bit, or unsupported interval rejects that profile before a sync pass and makes the overall operation fail. This prevents stale bytes from a preceding profile or a non-DWORD registry value from enabling unintended synchronization.
14. The service reads `ImageFile` and numbered-profile `RDMountPoint` only as bounded, terminated `REG_SZ` values. It rejects other registry types, truncated/oversized or odd-byte payloads, missing terminators, and embedded NULs. A missing or empty `ImageFile` still denotes an unused profile; malformed non-empty profile data is reported as an error and is not used as a path. A missing or malformed numbered-profile mount point fails that profile before querying its source volume.
15. The service reads `WantedDrive`, `VolumeID`, and synchronization status DWORDs with exact `REG_DWORD` type and four-byte length checks. A missing `WantedDrive` retains the legacy default `R`; a present value must be an uppercase ASCII drive letter. `VolumeID` remains required for every eligible profile (zero is not treated as a sentinel) and must be a valid DWORD before the source volume is queried. A malformed drive selector aborts the sync pass rather than selecting the wrong registry slot; interrupted-sync recovery skips status recovery when the drive selector is invalid.
16. Periodic scheduling reads `SyncLastSuccess` only as an exact eight-byte `REG_QWORD`. A missing value defaults to zero (never succeeded), preserving compatibility with profiles that have not completed a successful sync. A present value with the wrong type, short/oversized data, or another registry read error rejects that profile for the current periodic pass and reports an error rather than trusting an unvalidated timestamp.

## Suggested Windows 10 x64 validation

1. Build the complete source using the MinGW-w64 16.0.1 x64 distribution named in `readme.txt`.
2. Test folder-backed synchronization with shutdown save disabled and manual save only.
3. Test 5-, 15-, 30-, and 60-minute periodic settings; verify the service starts only when an automatic policy is configured.
4. Test shutdown save independently of periodic save.
5. Enable suspend sync for a small folder-backed profile. Exercise sleep and hibernation; after resume, verify that the queued worker completes and records success when the target is writable. Do not assume the save finished before the transition.
6. Repeat with a deliberately slow or large file copy. Verify that the worker stops starting new operations after its traversal budget expires and does not replace the destination with the unfinished temporary copy. Confirm that the OS proceeds into sleep; the worker may be paused and resume later, so this test does not prove that the pass completed before suspension.
7. Test Archive-only mode: synchronize a new/modified file, confirm the source Archive bit is cleared only on success, then modify the file again and confirm it is selected on the next pass.
8. Test source file changing during a copy; expect an error and an Archive bit left set for retry.
9. Test a locked destination, access denied, full destination volume, missing image, wrong source volume, and an image-unmount failure.
10. Test interruption by terminating a test synchronization process; on the next service start, confirm a stale `RUNNING` record is marked failed/interrupted.
11. Test the delete-removed-data option with disposable source/destination trees. Inject a copy failure (for example, destination volume full) and verify that no destination-only entries are pruned during that run. Inject a source-query access-denied error during pruning and verify that the affected destination entry and subtree are preserved while the sync reports failure. Add a destination junction beneath the destination root where the corresponding source entry is an ordinary directory; verify that synchronization fails, leaves the junction and its external target contents unchanged, and does not recurse or prune through the link. Remove the junction, retry, and verify that entries confirmed missing are removed. Remember that per-file replacements and a pruning pass are not a single whole-directory transaction.
12. Verify all registry status values and compare copied files, alternate streams, timestamps, ACLs, and file attributes against the expected source state. Repeat with mount-point profiles as well as drive-letter profiles.
13. For disposable profiles, test absent `SyncFlags`/`SyncInterval` values (default zero), valid `REG_DWORD` values, wrong registry types, short/oversized data, unknown flag bits, and unsupported intervals. Confirm malformed controls skip the profile and return an error, and that a malformed profile cannot inherit flags from the preceding profile.
14. For disposable drive-letter and numbered-mount profiles, test missing/empty `ImageFile`, valid `REG_SZ` paths, wrong types, truncated/oversized strings, odd byte counts, missing terminators, and embedded NULs. Repeat for numbered-profile `RDMountPoint`; verify malformed strings never reach path or volume APIs and the operation reports failure.
15. Test missing `WantedDrive` (legacy default `R`), valid A/Z boundaries, lowercase and out-of-range values, wrong registry type, and short/oversized values. Test missing/wrong-type/short/oversized `VolumeID` and valid serial values including zero. Verify invalid selectors never address a profile slot and invalid/missing volume IDs fail before the source volume is used. Also test malformed `SyncStatus` values during active and interrupted-sync recovery.
16. For periodic profiles, test missing `SyncLastSuccess` (treated as never succeeded), valid `REG_QWORD` timestamps, wrong registry types, short and oversized payloads, and other read failures. Confirm malformed present values are reported as errors and do not silently force or suppress a periodic run.

## Files retained from the monitoring increment

The source archive also retains the previously added monitoring work, including the versioned telemetry header, `RamDyn` counter publishing, and the Monitoring property-sheet page. That increment has its own `DEVELOPMENT_NOTES_MONITORING.md` file.


## Service stop behavior

An ordinary Service Control Manager stop reports `SERVICE_STOP_PENDING` before signaling the worker event. Active synchronization checks that event between directory entries and between backup-read/write chunks. An interrupted file transfer is discarded from its temporary sibling path, preserving the previous destination file; the current profile is marked failed with `ERROR_OPERATION_ABORTED`. Destructive pruning checks the same cancellation signal and stops at the next entry. Any entries already pruned before the stop request are not rolled back.

Stop checkpoints are updated at most once every two seconds while work is progressing, and are no longer sent for every completed file while the service is running. The status structure is protected while the control handler and workers report state. Pre-shutdown synchronization remains intentionally non-cancellable: the service signals worker shutdown only after its configured shutdown save has completed. A stop request cannot interrupt a synchronous Windows filesystem operation already in progress, so elapsed stop time can still depend on the OS call currently executing.
