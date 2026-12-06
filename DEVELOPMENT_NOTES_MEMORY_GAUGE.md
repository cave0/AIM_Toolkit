# Monitoring allocation gauge

The Monitoring tab includes a horizontal allocation gauge for a running dynamic RAM disk.

## Metric

- Numerator: `allocated_bytes` from the shared RamDyn telemetry snapshot.
- Denominator: `disk_size_bytes` from the same snapshot.
- Display: rounded percentage and a filled bar, capped at 100% for rendering if telemetry ever reports an inconsistent allocation value.
- Refresh: the monitoring page samples telemetry on its existing one-second timer while active.

The gauge describes how much of the configured RAM-disk capacity currently has allocated backing. It is not a measurement of resident physical RAM or host-wide memory pressure. In virtual-memory mode, the backing counter represents committed backing, not necessarily resident pages. The separate Available physical RAM field remains the host-memory indicator.

No telemetry ABI or driver protocol change is required. If the telemetry mapping is unavailable, the percentage is shown as `-` and the bar is empty. During a transient seqlock retry, the last valid sample is retained instead of replacing it with a false zero.

## Validation

Source-contract checks verify that the gauge consumes `allocated_bytes` and `disk_size_bytes`, uses a system highlight brush, redraws on telemetry updates, and is wired to the Monitoring dialog resource. Windows build/package CI validates compilation and resource compilation.

Runtime visual checks are still required on Windows for light/dark/high-contrast themes, zero allocation, partial allocation, full allocation, unavailable telemetry, and a telemetry mapping that closes while the Monitoring tab is active.
