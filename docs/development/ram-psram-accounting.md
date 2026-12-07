# RAM and PSRAM accounting on ESP32-S3 N16R8

Why a board with 8 MiB of physical PSRAM reports about 5.19 MiB of PSRAM heap.

All numbers below come from the unmodified baseline build
(`8d1fc7a1`, ESP-IDF v5.5.3, board `esp32_s3_n16r8`) and its linker map
`application/edge_agent/build/edge_agent.map`.

## Sources

| Value | Source |
| --- | --- |
| 8 MiB PSRAM | chip capability, `esp_psram_get_size()` |
| registered heap | `heap_caps_get_total_size(MALLOC_CAP_SPIRAM)` |
| physical RAM | `esp_psram_get_size()` / `SOC_EXTRAM_DATA_SIZE` |

## Linker map evidence

```
_instruction_reserved_start       0x42000020
_instruction_reserved_end         0x4221656a     -> 0x216550 = 2 188 626 B (2.09 MiB)
_rodata_reserved_start            0x3c220020
_rodata_reserved_end              0x3c2c8b68     -> 0x0a8b48 =   691 528 B (0.66 MiB)
.ext_ram.dummy                    0x3c000020     size 0x2cffe0 = 2 949 088 B
_ext_ram_bss_start                0x3c2d0000
.ext_ram.bss                      0x3c2d0000     size 0x6388   =    25 480 B
_ext_ram_bss_end                  0x3c2d6388
```

`_ext_ram_bss_end - PSRAM base = 0x2d6388 = 2 974 600 B`, so

```
8 388 608 B (8 MiB) - 2 974 600 B = 5 414 008 B ≈ 5.16 MiB
```

which is the PSRAM heap reported at runtime (the ~5.19 MiB figure in the
diagnostics report is the same region after allocator metadata and alignment).

## Where the missing 2.97 MiB actually goes

* `CONFIG_SPIRAM_FETCH_INSTRUCTIONS=y` + `CONFIG_SPIRAM_XIP_FROM_PSRAM=y`:
  the application's `.text` (2 188 626 B) is mapped into the PSRAM instruction
  window at `0x42000000`. The CPU executes from PSRAM instead of the flash cache.
* `CONFIG_SPIRAM_RODATA=y`: `.rodata` (691 528 B) is mapped into the PSRAM data
  window at `0x3c220000`.
* `.ext_ram.dummy` (2 949 088 B) is emitted by the linker script to reserve the
  range from the PSRAM base up to `_ext_ram_bss_start`, so that `.ext_ram.bss`
  never overlaps the MMU-mapped code/data pages. It is a *layout reservation* for
  the two mapped regions above plus their page alignment, not lost memory.
* `.ext_ram.bss` (25 480 B) is real static data that lives in PSRAM.

So the 2.97 MiB is **not** reserved by a vendor, by the bootloader or by an
opaque limit: it holds the firmware's own code and read-only data, which would
otherwise be fetched from flash. Disabling XIP (`CONFIG_SPIRAM_FETCH_INSTRUCTIONS=n`,
`CONFIG_SPIRAM_RODATA=n`, `CONFIG_SPIRAM_XIP_FROM_PSRAM=n`) would return most of
it to the heap, at the cost of flash-cache latency for code and rodata.

## Reporting rules

* `physical_total_bytes` — chip capacity (`esp_psram_get_size()`).
* `heap_registered_bytes` — `heap_caps_get_total_size(MALLOC_CAP_SPIRAM)`.
* `outside_heap_bytes` — `physical_total_bytes - heap_registered_bytes`; a
  difference, and the only honest statement when the exact split is unknown.
* Internal RAM has no "outside heap" figure we can measure from an application,
  so it is reported as `null`; internal SRAM is also used by ROM, the IDF
  static allocations and the DMA-capable pools before the heap is registered.

## Internal RAM

`heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)` returns the
registered internal heap only (≈ 323 KB of the 512 KB SRAM on ESP32-S3). The
difference is ROM-reserved DRAM, static `.data`/`.bss`, the `.dram0.dummy`
reservation of the MMU/IDF regions and the per-core interrupt stacks. We do not
report it as a measured value; only `used/free/min minimum/largest block` are
real allocator numbers.
