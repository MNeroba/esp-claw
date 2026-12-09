# DATA backup and offline recovery

Use [data_backup.py](data_backup.py) to export DATA to a verified ZIP on a
computer, check SHA-256 manifests, and recover a selected scope to a new local
directory. See [backup and recovery instructions](../docs/development/data-backup.md).
Device-side restore is not yet enabled.

# Build footprint report

`xip_footprint.py` reports linked section sizes and PSRAM page geometry for the
current **ESP32-S3 / ESP-IDF 5.5.3 / 64 KiB MMU / dual-XIP** configuration. It
does not contact a board, rebuild firmware, change configuration, or measure
runtime heap usage. Python's standard library and the existing ESP-IDF `nm`
and `size` tools are sufficient.

## Usage

From the repository root, export the ESP-IDF environment, then run:

```bash
python3 tools/xip_footprint.py \
  --elf application/edge_agent/build/edge_agent.elf \
  --map application/edge_agent/build/edge_agent.map \
  --sdkconfig application/edge_agent/sdkconfig \
  --psram-bytes 8388608
```

`--psram-bytes` is required. Supply the physical capacity of the intended board;
`CONFIG_SPIRAM_TYPE_AUTO` does not prove that a board has 8 MiB. ECC-enabled
configurations are rejected because their usable-capacity reduction is not
modeled. The optional map argument cross-checks layout symbols against the ELF
to catch a stale or unrelated map.

If the toolchain is not on `PATH`, provide its prefix, including the directory:

```text
--tool-prefix /path/to/xtensa-esp-elf/bin/xtensa-esp32s3-elf-
```

Save a baseline before changing/rebuilding firmware:

```bash
python3 tools/xip_footprint.py \
  --elf /path/to/baseline/edge_agent.elf \
  --sdkconfig /path/to/baseline/sdkconfig \
  --psram-bytes 8388608 --format json > /path/to/baseline/xip.json

python3 tools/xip_footprint.py \
  --elf application/edge_agent/build/edge_agent.elf \
  --sdkconfig application/edge_agent/sdkconfig \
  --psram-bytes 8388608 --baseline /path/to/baseline/xip.json
```

JSON output includes SHA-256 identities for its inputs, section addresses,
linker boundaries, page counts, and deltas when a baseline is supplied. Deltas
are current minus baseline. Comparing different physical capacities or different
supported scopes fails explicitly.

## Reading the result

- `shrink_bytes_to_remove_one_page` uses linker boundaries, including the
  segment's initial offset. At an exact page boundary, removing another page
  requires a full page of reduction; the answer is not zero.
- `growth_bytes_before_next_page` is how many linked bytes still fit. At an
  exact boundary it is zero; the next byte needs another page.
- `main_psram_region_bytes` is the geometric main region after XIP pages and
  external BSS/noinit. It precedes allocator metadata and boot allocations.
- `reclaimed_rodata_gap_bytes` is a separate potential heap pool. It is counted
  only when memory protection preconfiguration is enabled. ESP32-S3 instruction
  gaps are not reclaimable through the SDK's heap-registration path because
  instruction/data address spaces are separate.
- `total_psram_region_budget_bytes` sums the geometric pools. It is **not**
  `free`, `minimum_free`, or `largest_free_block`. Separate pools cannot satisfy
  one allocation spanning both. Reclaiming a rodata page can increase the main
  region by 64 KiB while adding much less to the total budget, because its tail
  was already reclaimable.
- `.ext_ram.dummy` is a virtual linker skip, not an additional physical
  allocation. The tool does not add it again to XIP page reservations.
- IRAM totals include its vectors, code, padding, data and BSS sections;
  `.dram0.dummy` is excluded to avoid counting the alias reservation twice.

The model assumes the standard S3 linker placement, successful PSRAM startup
and gap registration, and the explicit physical capacity supplied by the caller.
It rejects other targets/SDK versions, non-64-KiB pages, one-sided/disabled XIP,
ECC and incompatible linker layouts instead of guessing. A generated sdkconfig
identifies the intended SDK version; use matching build artifacts, not files
from different builds. Hardware checks remain necessary for runtime headroom,
fragmentation and latency.

### SDK basis

The calculations follow ESP-IDF **v5.5.3** sources:

- `components/esp_psram/system_layer/esp_psram.c`: `s_xip_psram_placement`,
  `s_psram_mapping`, `esp_psram_extram_add_to_heap_allocator`.
- `components/esp_psram/xip_impl/mmu_psram_flash.c`:
  `mmu_psram_get_rodata_alignment_gap_info`.
- `components/esp_system/ld/esp32s3/sections.ld.in`: instruction/rodata reserved
  symbols and the page-aligned external RAM sections.
- `components/soc/esp32s3/include/soc/soc.h`: separate IROM/DROM virtual ranges.

## Arithmetic regression checks

```bash
python3 -m unittest discover -s tools/tests -v
```

These tests require neither a device nor the cross toolchain. They cover exact
page boundaries, the S3 rodata-gap tradeoff, disabled gap reclamation, baseline
comparability, parser formats, stale maps, and unsupported input rejection.
