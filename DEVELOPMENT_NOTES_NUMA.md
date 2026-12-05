# AIM Toolkit Phase 3 — NUMA-aware allocation

Target: Windows 10 x64

This increment adds a NUMA preference to the dynamic RAM-disk worker and its management UI. It does not modify the Arsenal Image Mounter driver or the existing persistence service.

## User-visible options

The Advanced/Memory Type page now includes a NUMA preference selector:

- **Windows default**: retains the pre-existing allocation path.
- **Automatic local-node preference**: queries the NUMA node associated with the processor currently running the allocation call and uses that node as the preferred node.
- **NUMA node N (preferred)**: asks Windows to prefer a selected node.

The selection is stored as the `NumaNode` DWORD in the normal settings and per-RAM-disk profiles. The command line parameter is appended after the existing `Removable` parameter:

- `-1`: Windows default (also used when the parameter is omitted for backward compatibility).
- `-2`: automatic local-node preference.
- `0` through `65535`: an explicit preferred node, validated against the system's NUMA topology.

The Monitoring page reports the configured preference. It does **not** claim that every allocation physically resides on that node.

## Allocation paths

### Virtual memory and large pages

`RamDyn/RamDyn.c` routes dynamic backing-block allocations through `allocate_virtual_block()` and releases those blocks through `free_virtual_block()`.

- With Windows default selected, the previous `NtAllocateVirtualMemory` / `NtFreeVirtualMemory` path is retained.
- With a NUMA preference, `VirtualAllocExNuma()` is attempted.
- If a preferred-node allocation fails, ordinary `VirtualAllocEx()` is attempted as a fallback.
- The same helper is used for the large-page mode; its existing `MEM_LARGE_PAGES` allocation flags and block-size alignment remain in effect.

`VirtualAllocExNuma()` specifies a preferred node, not a hard placement guarantee. Windows may allocate from another node.

### AWE physical pages

AWE allocations use `AllocateUserPhysicalPagesNuma()`:

1. Try the explicit node or the node local to the current allocation thread.
2. If the call does not supply the complete requested page count, free any partial page allocation.
3. Try other valid nodes reported by the system.
4. Fall back to `AllocateUserPhysicalPages()`.

The existing AWE privilege requirement (`SeLockMemoryPrivilege`) is unchanged. Partial allocations are released before another attempt, and an incomplete final allocation is released before reporting failure.

### Topology enumeration

`GetNumaHighestNodeNumber()` is treated as an upper bound, not as a node count. Candidate IDs are probed with `GetNumaAvailableMemoryNodeEx()` because the highest node ID is not a node count and a sequential range cannot be treated as a dense list.

## Source changes

- `RamDyn/RamDyn.c`: NUMA topology helpers, preferred-node VirtualAlloc/AWE allocation, optional parameter parsing, telemetry publication.
- `RamDiskUI/RamDiskUI.c`: UI selector, settings persistence, per-disk profile handling, startup command-line propagation, Monitoring display.
- `RamDiskUI/resource.rc`: expanded Advanced and Monitoring pages and new controls.
- `RamDiskUI/resource.h`: new resource IDs.
- `inc/numa.h`: shared sentinel values for Windows default and automatic preference.
- `inc/telemetry.h`: telemetry version 2 and NUMA policy fields.
- `changelog.txt`: Phase 3 entry.

## Compatibility and limitations

- Existing command lines that omit the final NUMA parameter continue to select Windows-default allocation.
- This change targets Windows 10 x64 and sets `_WIN32_WINNT` to `0x0601` before including Windows headers so the NUMA API declarations are available from the Windows 7 API baseline.
- NUMA preference affects dynamic RAM-disk backing allocations. It does not pin worker threads to processors.
- Virtual/large-page allocation telemetry reports the configured preference, not actual page-by-page NUMA placement.
- AWE may fall back to another node or to system allocation if the preferred node cannot satisfy the request.
- This increment does not implement per-node capacity dashboards, affinity policy, interleaving, NUMA balancing, or live resizing.
- The driver is unchanged.

## Build and verification

The supplied project README specifies MinGW-w64 16.0.1 x64 and the `comp_all.bat` build script. Build on Windows 10 x64 from the extracted source tree:

```bat
comp_all.bat
```

Then follow the existing project packaging instructions and ensure the matching Arsenal driver/API binaries are installed. The precompiled executables in the source archive are not updated by editing C sources.

Static checks performed for this source increment include:

- archive and patch integrity;
- resource ID consistency;
- command-line compatibility checks for old and new TRIM/non-TRIM argument counts;
- source line-ending preservation;
- presence of NUMA allocation paths and the fallback/free paths;
- structural delimiter checks.

A Windows compilation, installer run, and NUMA runtime test have **not** been performed in this environment. Those remain required before using this build on a production RAM disk.
