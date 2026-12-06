# AIM Toolkit: Windows 10 x64 monitoring increment

This increment extends the Monitoring page with checkpointed lifetime statistics. It does not modify the Arsenal kernel driver, implement NUMA allocation, or change RAM-disk content/image persistence behaviour.

## Changed files

- `inc/telemetry.h` — version 4 shared-memory telemetry structure and stable mapping-name helper.
- `RamDyn/RamDyn.c` — allocation/I/O/reclamation counters, shared-memory publisher, per-mount-point lifetime-statistics persistence, process-owner checking, and a 500 ms telemetry worker.
- `RamDiskUI/RamDiskUI.c` — read-only mapping client, snapshot reader, rate calculation, lifetime metrics display, and the fourth property-sheet page.
- `RamDiskUI/resource.h` — resource identifiers for the Monitoring page.
- `RamDiskUI/resource.rc` — Monitoring page layout.

## IPC and security

`RamDyn.exe` creates a named page-file mapping in the `Global\\` namespace. The name is derived from a case-insensitive FNV-1a hash of the mount-point path (normalizing `/` to `\\`). The service-side writer receives full access; Administrators receive full access; Built-in Users receive read access. `RamDiskUI.exe` opens the mapping using `FILE_MAP_READ`.

The shared structure includes a magic value, ABI version 4, structure size, owner PID, state, lifetime counters, and a sequence field. The writer publishes updates using an odd/even sequence counter. The GUI reads the sequence using aligned volatile reads and memory barriers; it does not use interlocked read-modify-write operations on its read-only mapping.

If a mapping already exists, a new `RamDyn.exe` checks the recorded owner PID. It will not overwrite a mapping while its previous owner process is still running. A stale mapping can be reinitialized after the previous owner has exited. Telemetry is optional: failure to create or map the telemetry object does not prevent the RAM disk from mounting.

## Metric definitions and limitations

- **Configured capacity** is the virtual disk size reported to the proxy.
- **Allocated backing / peak backing** are the current/high-water number of allocated backing blocks multiplied by the configured block size. In AWE and large-page modes this corresponds to allocated physical backing. In ordinary virtual-memory mode it is committed backing capacity, not a measurement of resident working-set RAM. It must not be presented as exact physical RAM usage.
- **Session read/write totals and throughput** count bytes requested through the `RamDyn` read/write handlers. Initial image-file preloading is not included. The existing write handler increments the counter before backing allocation, so request totals do not guarantee that every write was successfully backed.
- **Lifetime read/write totals** are accumulated per mount-point path and stored under `HKLM\\SOFTWARE\\AIM-tk\\Statistics\\<path-hash>`. RamDyn checkpoints them at 60-second intervals. A forced process termination or power loss can lose activity since the last checkpoint; a registry access failure disables persistent statistics but does not affect disk creation.
- **Lifetime peak backing** is the maximum backing allocation observed across sessions. **Lifetime maximum read/write throughput** is the highest one-second-normalized rate observed by the 500 ms telemetry sampler; it is a sampled peak, not a hardware benchmark. These values are checkpointed with the totals.
- Lifetime metrics are per normalized mount-point path. Moving a disk to another mount point starts a separate record; changing a drive letter does not migrate old statistics.
- **UNMAP-released** and **zero-write releases** count full backing blocks that the existing code marks as released through its TRIM/UNMAP or all-zero-write paths. Partial-block zeroing is not counted. The original release paths do not inspect the return values from `NtFreeVirtualMemory` / `FreeUserPhysicalPages`; these counters therefore reflect AIM's internal block accounting, not independent confirmation that Windows accepted every memory-release call.
- **Allocation failures** count backing-block allocation failures in the virtual/AWE/image-preload paths. They are not a count of all Windows memory-management errors or telemetry setup errors.
- **Low-memory warnings** count calls that reach the low-memory warning path; the UI message itself is throttled by the existing code.
- **Available physical RAM** comes from `GlobalMemoryStatusEx` and describes the whole system, not memory attributable to one RAM disk.
- The telemetry publisher refreshes every 500 ms; the GUI refreshes every 1 second while the Monitoring page is active. A last-update age above 2.5 seconds is reported as stale.

## Build requirements

The archive's `readme.txt` specifies MinGW-w64 16.0.1 x64. It expects the toolchain in a `mingw64` directory at the root of the same drive as the sources; adapt the batch scripts if using another location.

From the source root on Windows, run:

```bat
comp_all.bat
```

The repository README also explains that a full release requires the separate Arsenal driver package under `files\driver`, plus `aim_cli.exe`, `aim_ll.exe`, and `aimapi.dll` in `files`. After compiling, run `make_release.bat` to build the installer (7-Zip x64 is required by that script).

The prebuilt binaries and CAB data shipped in the source archive are not rebuilt by this source edit. Do not distribute the existing installer/CAB as though it contains the new Monitoring page; rebuild the executables and release package on the target Windows toolchain first.

## Suggested verification on Windows 10 x64

1. Build the source using the specified x64 MinGW toolchain.
2. Install on a test system with a matching Arsenal driver/API package. Run with the required administrative privileges.
3. Create a dynamic RAM disk using Virtual allocation. Open the Monitoring tab and confirm configured capacity, backing allocation, and status.
4. Copy and read a known dataset. Confirm read/write totals and approximate rates move in the expected direction.
5. Delete data and verify that reclamation counters change only when complete backing blocks are released. Do not assume partial-block zeroing will increase these counters.
6. Repeat with AWE and large-page allocation where the system is configured to support them.
7. Test a mount-point directory as well as a drive letter.
8. Restart a dynamic RAM disk at the same mount point while the Monitoring page is open; verify that stale mapping ownership is detected and the new process publishes fresh data.
9. Confirm that a telemetry mapping failure does not stop RAM-disk creation.
10. Check the dashboard against independent system/process measurements. In Virtual mode, do not equate allocated backing capacity with resident physical RAM.
11. Restart the same mount point and confirm lifetime read/write totals and peak metrics persist. Terminate RamDyn abruptly immediately after activity and confirm that any lost data is bounded by the last successful 60-second checkpoint. Deny write access to the statistics registry key and verify that disk creation still succeeds while the UI reports lifetime metrics as unavailable.

## Validation status

The source was statically reviewed for matching writer/reader ABI, resource-ID coverage, atomic updates to the shared counters, balanced braces, and the fourth property-sheet page. This environment does not contain the specified Windows MinGW toolchain or Windows SDK headers, so the modified executables have **not** been compiled or runtime-tested here. Windows 10 x64 build and runtime verification remain required before deployment.
