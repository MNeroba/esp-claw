# XIP placement experiments

These fragments are **experimental** and must not be merged into production
`sdkconfig.defaults`. The production config remains:

```text
CONFIG_SPIRAM_XIP_FROM_PSRAM=y
CONFIG_SPIRAM_FETCH_INSTRUCTIONS=y
CONFIG_SPIRAM_RODATA=y
```

`CONFIG_SPIRAM_XIP_FROM_PSRAM` is a Kconfig helper that selects both child
options, so it must be unset before either child can be overridden.

## Build separately

```bash
cd application/edge_agent
export IDF_PATH=...
. "$IDF_PATH/export.sh"

cp sdkconfig /tmp/xipB-config
cat docs/development/xip-experiments/xip-b.fragment >> /tmp/xipB-config
idf.py -B /tmp/xipB -D SDKCONFIG=/tmp/xipB-config build

cp sdkconfig /tmp/xipC-config
cat docs/development/xip-experiments/xip-c.fragment >> /tmp/xipC-config
idf.py -B /tmp/xipC -D SDKCONFIG=/tmp/xipC-config build
```

Appending the fragment after the full sdkconfig is intentional: the last
`CONFIG_*` line wins. Verify the **generated** `config/sdkconfig.h` and linker
map; do not trust the fragment alone.

## Safety

Do not flash B/C until FATFS, NVS, wear-levelling and other cache-disabled paths
have been verified on that exact image. The production default is unchanged.

Results from the 2026-12-08 run are in
[`../memory-optimization-runtime-stability.md`](../memory-optimization-runtime-stability.md).
