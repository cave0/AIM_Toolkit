# Phase 4 — live growth of dynamic RAM disks

## Implemented scope

The first resize implementation is intentionally narrow:

- AIM-created, dynamic, in-memory RAM disks only (`RamDyn`); image-backed disks are rejected.
- MBR partition style with exactly one partition, partition number 1, starting at `MBR_SPACE`, and NTFS partition type.
- NTFS filesystem only.
- Growth only. The UI asks for a positive increment in MiB; it does not accept a target capacity or provide shrinking.
- The requested increment must be aligned to the logical sector size and NTFS cluster size. The MBR 32-bit sector-count limits are checked before changing the LUN. An increment that fits inside the already-allocated RamDyn backing-table capacity is allowed without reallocating that table.

GPT, multiple partitions, exFAT/FAT/ReFS, image-backed disks, and shrinking are not supported by this first implementation.

## Control path

`inc/telemetry.h` advances the shared telemetry structure to version 3 and appends a one-request-at-a-time control record. A per-mount-point global event wakes a resize worker in `RamDyn`. The monitoring tab opens the mapping for write only when the user submits a request; normal telemetry access remains read-only. `RamDiskUI/manifest` now requests `requireAdministrator`, matching the mapping ACL that grants control-write access only to Administrators and SYSTEM. The request slot is reserved with an interlocked status transition before its byte increment is published and the event is signaled.

The worker does not accept a request until the mount has reached the running state. The UI only enables the control when the telemetry reports a running, dynamic NTFS RAM disk and the resize worker is available.

## Resize sequence and concurrency

1. Validate the mounted filesystem, logical sector and cluster alignment, the one-volume disk extent, the matching PhysicalDrive number, and the current single-partition MBR layout. Validate the MBR sector-count limit.
2. Calculate the new RamDyn metadata-table capacity. Under `metadata_lock`, allocate replacement `ptr_table` or AWE PFN/allocated-block arrays, copy the old contents, zero the added tail, publish the new arrays and free the old arrays. I/O handlers and the cleanup scanner use the same lock when reading or modifying these arrays. A separate `cleanup_lock` spans a complete background volume-bitmap cleanup cycle and is held across resize, preventing the cleaner from using stale volume geometry while allowing proxy I/O to continue.

For folder-mounted RAM disks, the background cleaner resolves the mount point's volume target using `FSCTL_GET_REPARSE_POINT`. It now requires a successful open/query, a mount-point reparse tag, complete returned data, aligned in-bounds substitute-name offsets/lengths, and a volume-GUID target before using that path. If the mount point disappears or the reparse data cannot be validated, the optional cleaner exits without attempting volume-bitmap operations; the RAM disk remains mounted, but background cleanup is unavailable for that process.
3. Release `metadata_lock` before calling `ImScsiExtendDevice`. The supplied Arsenal driver source updates the proxy LUN's `DiskSize` and issues `StoragePortNotification(BusChangeDetected, ...)` during this operation. A bus-change notification can cause new disk I/O; the expanded arrays are already published, and the metadata lock is not held across the notification.
4. When driver extension succeeds, publish the new proxy capacity. Refresh disk size/properties, grow partition 1 by the byte increment with `IOCTL_DISK_GROW_PARTITION`, then call `FSCTL_EXTEND_VOLUME` with the new total volume size in sectors.

The metadata capacity may remain larger than the current disk if the driver extension fails after the arrays have been expanded. This is safe: the extra table entries are zeroed and are not exposed as disk LBAs. Retaining that allocation allows a subsequent attempt to reuse the prepared capacity.

The driver extension is irreversible from this user-mode workflow. An error after it succeeds is reported as **Partial**, not as a rolled-back failure. In particular, failures refreshing disk properties or growing the partition can leave a larger LUN with the old partition size; those cases require manual recovery before another resize attempt. A filesystem-extension failure occurs after the partition has grown and is also reported as partial.

## API units

- `ImScsiExtendDevice`: byte increment. The supplied AIM API forwards this increment to the driver.
- `IOCTL_DISK_GROW_PARTITION` / `DISK_GROW_PARTITION.BytesToGrow`: byte increment.
- `FSCTL_EXTEND_VOLUME`: new total volume size in sectors. The code derives the sector count from the new volume byte size and the mounted volume's logical bytes-per-sector.

The Microsoft documentation describes `IOCTL_DISK_UPDATE_DRIVE_SIZE` as refreshing the device extension with the current media size and `FSCTL_EXTEND_VOLUME` as extending a mounted volume only when the backing partition has enough sectors. The sector-unit use for `FSCTL_EXTEND_VOLUME` is corroborated by the VeraCrypt implementation's `nTotalSectors` parameter and call site.

## Build and validation status

Source-level review was performed against the supplied AIM Toolkit and Arsenal Image Mounter driver sources. The matching driver implementation was checked for proxy-disk size handling, work-item completion, and bus-change notification ordering. The control flow, status handling, alignment checks, MBR limits, and metadata-array growth paths were statically inspected.

**This package has not been compiled or exercised on Windows.** The current environment does not contain the MinGW-w64 toolchain or Windows SDK used by this repository. On the Windows build machine, rebuild both `RamDyn` and `RamDiskUI` together because the telemetry ABI is now version 3 and the UI manifest now requires elevation. The repository's `comp_all.bat` invokes the component batch files and expects the MinGW-w64 toolchain in the source drive root, as documented in `readme.txt`.

## Required Windows test matrix before deployment

- Virtual allocation mode, AWE mode, and large-page mode (where available).
- 512-byte and 4-KiB logical sectors; multiple valid NTFS cluster sizes.
- Concurrent read/write/UNMAP and active background cleanup while extending.
- Folder-mounted cleaner startup with a valid volume mount point, then with the mount path removed, inaccessible, retargeted to a non-volume junction, and with a failed/truncated reparse query. Invalid cases must stop the optional cleaner without using an invalid path or writing outside its local stack buffer.
- One normal increment, repeated increments, an increment that stays within the current RamDyn block count, a request that crosses a RamDyn block boundary, and a request at the MBR size limit.
- Invalid alignment, non-NTFS volume, image-backed disk, GPT, multi-partition disk, and unsupported volume extent: all must fail before driver extension.
- Fault injection at driver extension, drive-size refresh, partition growth, and NTFS extension; confirm the reported Failed/Partial classification and document manual recovery for partial states.
- Confirm Windows reports the new disk, partition, and NTFS sizes; run `chkdsk /scan` and verify data across the pre-growth boundary.

Do not deploy this phase to production until the Windows build and the test matrix above pass.
