# Phase 4 resize — verification report

## Result

The source package and patch pass the build-independent checks listed below. This is **not** a Windows build or runtime certification.

## Checks performed

| Check | Result | Detail |
|---|---|---|
| Source archive integrity | PASS | `unzip -t` reported no compressed-data errors |
| Delta archive integrity | PASS | `unzip -t` reported no compressed-data errors |
| Patch application | PASS | `patch --dry-run -p1` succeeded against `AIM_Toolkit_numa_source.zip` |
| Patch reproduction | PASS | Applying the patch to a clean Phase 3 extraction reproduced all six changed source/resource files in the Phase 4 archive byte-for-byte |
| Full source archive vs working tree | PASS | No differences found |
| C delimiter sanity | PASS | Parenthesis, bracket, and brace balance checked in both modified C files after stripping comments and literals |
| Telemetry ABI | PASS (layout calculation) | 64-bit layout is 168 bytes; `resize_status` offset 144, request bytes 152, error 160, supported flag 164 |
| UI/worker control protocol | PASS (static) | Both use telemetry version 3 and the same path-derived resize-event naming helper |
| Resize implementation placeholders | PASS | No TODO/FIXME/not-implemented markers in the resize function |

## Windows build status

NOT RUN. This environment has Clang but no MinGW-w64 compiler, Windows SDK headers, `windres`, MSBuild, or Wine. The repository's component batch files explicitly require the MinGW-w64 toolchain. Therefore neither `RamDyn.exe` nor `RamDiskUI.exe` was compiled here.

## Runtime status

NOT RUN. The test machine needs Windows 10 x64, the matching Arsenal Image Mounter driver/API, and the built AIM components. The live-resize test matrix remains outstanding, including AWE/virtual/large-page modes, 512-byte and 4-KiB sectors, concurrency under I/O and cleanup, repeated growth, and fault injection at each irreversible stage.

## API contract cross-check

- `DISK_GROW_PARTITION.BytesToGrow` is a positive or negative byte increment, not a target partition size. Microsoft documentation: https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ns-winioctl-disk_grow_partition
- `IOCTL_DISK_GROW_PARTITION` requires free space after the specified partition; Microsoft documentation: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntdddisk/ni-ntdddisk-ioctl_disk_grow_partition
- `IOCTL_DISK_UPDATE_DRIVE_SIZE` refreshes device-extension drive-size information and returns a `DISK_GEOMETRY` output structure; Microsoft documentation: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntdddisk/ni-ntdddisk-ioctl_disk_update_drive_size
- `FSCTL_EXTEND_VOLUME` extends a mounted volume only when the underlying partition has enough sectors; Microsoft documentation: https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_extend_volume
- The sector-unit convention for the `FSCTL_EXTEND_VOLUME` input is corroborated by VeraCrypt's implementation, which names the parameter `nTotalSectors` and passes `newDataAreaSize / BytesPerSector`: https://github.com/veracrypt/VeraCrypt/blob/master/src/ExpandVolume/ExpandVolume.c

## Deployment gate

Do not deploy until both components build successfully with the project's specified MinGW-w64 version and the Windows runtime/failure-injection matrix passes. A failure after driver extension can leave the disk larger than its partition; a failure after partition growth can leave NTFS smaller than the partition. Those are partial states, not rollback-safe failures.

## Package hashes

- `AIM_Toolkit_phase4_resize_source.zip`: `5abdac3facab659c2205024bf2468e5c9b8db9c82988f5222358e79f0e4e9489`
- `AIM_Toolkit_phase4_resize_delta.zip`: `29f3f9b0378c52148c29735d892b53958ecdb979eda2f80d6b71ccda37c897d3`
- `AIM_Toolkit_phase4_resize.patch`: `5a787690338b36b156af20c830b6c06451cac8c66485fd000ccab1465c6d0704`
