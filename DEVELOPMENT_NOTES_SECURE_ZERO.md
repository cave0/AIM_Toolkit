# RAM-disk backing-memory zeroization

## Policy

RamDyn clears every complete backing block before explicitly returning it to the Windows memory allocator.

- Virtual and large-page backing blocks are cleared with SecureZeroMemory in the common free_virtual_block release helper, before VirtualFree or NtFreeVirtualMemory.
- AWE physical pages are mapped into the reserved AWE window, cleared with SecureZeroMemory, explicitly unmapped with MapUserPhysicalPages(..., NULL), and only then passed to FreeUserPhysicalPages.
- Because both the all-zero write reclamation path and UNMAP/TRIM release path use these helpers, the wipe is applied to both paths. Partial AWE allocations returned during allocation fallback also pass through the same AWE release helper.

This is unconditional. It is not exposed as a UI preference because returning a backing block without clearing it would bypass the security policy. The cost is one memory write across a block at the point where the block is already being released.

## Failure handling

AWE zeroization cannot safely be skipped if the page mapping or unmapping fails. The helper marks AWE I/O failed and refuses to free the pages when it cannot complete the map/clear/unmap sequence. Existing failure propagation keeps the RAM disk in its failed I/O state rather than silently returning uncleared pages. AWE clear length is checked against the reserved mapping-window size and the page-size multiplication limit.

The virtual-backed helper uses the same complete-block clear before calling the existing release API. Its existing release API return handling is unchanged; this change does not add a new recovery path for an operating-system release failure.

## Scope and limitations

This covers explicit backing-block releases initiated by RamDyn while it is running, including data reclamation and UNMAP/TRIM. It does not claim to wipe:
- RAM-disk blocks still allocated when RamDyn terminates or is forcibly terminated;
- data in image files, destination folders, or other external persistence targets;
- copies that may exist in application buffers, filesystem caches, page files, crash dumps, or hibernation files;
- data after sudden power loss or a system crash.

This is a defense-in-depth measure for returning released backing memory, not a whole-machine secure-erasure guarantee or a substitute for OS-level data-at-rest controls.

## Validation

Source-contract tests verify that virtual blocks are securely cleared before their release calls, AWE pages are securely cleared and unmapped before FreeUserPhysicalPages, and all explicit AWE page release paths continue to funnel through the common helper. Windows x64 CI verifies compilation and packaging. Runtime tests should exercise both virtual and AWE allocation modes, full-block UNMAP, partial-block UNMAP, and all-zero write reclamation while monitoring I/O error state and allocation counters.
