# RAM and PSRAM accounting on ESP32-S3 N16R8

Why physical PSRAM capacity differs from the memory registered with the heap
allocator. The difference depends on the firmware's linked code and data, so
the historical 5.19 MiB example below is not a fixed limit for this board.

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

This is the main continuous region before allocator metadata and boot-time
allocations. With `CONFIG_SPIRAM_PRE_CONFIGURE_MEMORY_PROTECTION=y`, ESP-IDF
5.5.3 also returns the tail of the rodata page as a separate heap pool on
ESP32-S3. For the archived addresses above, that gap is
`0x3c2d0000 - 0x3c2c8b68 = 29,848 B`, giving a combined region budget of
`5,443,856 B` (about 5.19 MiB) before allocator overhead. The extra pool,
rather than allocator metadata, explains why the combined budget exceeds the
main region. Actual registered/free heap must be read from the device.

The instruction-page tail cannot be returned as heap on ESP32-S3 because its
instruction and data virtual address spaces are separate. Reducing text past
a page boundary can therefore recover an entire 64 KiB page. Reducing rodata
past a boundary also enlarges the main region, but the existing returned tail
pool must be subtracted when calculating the net change. The linker
`.ext_ram.dummy` is the same layout reservation and must not be added to the
XIP page count a second time.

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
it to the heap, but also changes code/data access and cache behavior during
flash operations. A different XIP configuration requires separate validation,
particularly for firmware that uses task stacks in PSRAM.

## Reporting rules

* `physical_total_bytes` — chip capacity (`esp_psram_get_size()`).
* `heap_registered_bytes` — `heap_caps_get_total_size(MALLOC_CAP_SPIRAM)`.
* `outside_heap_bytes` — `physical_total_bytes - heap_registered_bytes`; a
  difference, and the only honest statement when the exact split is unknown.
* Internal RAM has no "outside heap" figure we can measure from an application,
  so it is reported as `null`; internal SRAM is also used by ROM, the IDF
  static allocations and the DMA-capable pools before the heap is registered.

## Report the current build

After exporting the ESP-IDF environment, run from the repository root:

```bash
python3 tools/xip_footprint.py \
  --elf application/edge_agent/build/edge_agent.elf \
  --map application/edge_agent/build/edge_agent.map \
  --sdkconfig application/edge_agent/sdkconfig \
  --psram-bytes 8388608
```

This report reads the actual linker symbols, checks the optional map against
the ELF, and calculates instruction/rodata pages, distance to page boundaries,
the main region and the reclaimable rodata tail. Physical capacity is an
explicit input; `AUTO` in sdkconfig is not a measurement of chip capacity.
It targets ESP32-S3 with ESP-IDF 5.5.3, both XIP options and 64 KiB pages.
Unsupported targets/configurations fail instead of using an approximate model.

Use `--format json` to save a baseline and `--baseline /path/to/xip.json` to
compare a later build. See [the tool guide](../../tools/README.md) for all
options and arithmetic checks. These are geometric region budgets before
allocator overhead and runtime allocations; use the existing Status API for
actual free/minimum heap and the largest free block on a running board.

## Internal RAM

`heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)` returns the
registered internal heap only (≈ 323 KB of the 512 KB SRAM on ESP32-S3). The
difference is ROM-reserved DRAM, static `.data`/`.bss`, the `.dram0.dummy`
reservation of the MMU/IDF regions and the per-core interrupt stacks. We do not
report it as a measured value; only `used/free/min minimum/largest block` are
real allocator numbers.
