"""Arithmetic and input validation, independent of a device or cross toolchain."""
import copy
import unittest

from tools import xip_footprint as xip


CONFIG = """# Espressif IoT Development Framework (ESP-IDF) 5.5.3 Project Configuration
CONFIG_IDF_TARGET="esp32s3"
CONFIG_MMU_PAGE_SIZE=0x10000
CONFIG_SPIRAM=y
CONFIG_SPIRAM_FETCH_INSTRUCTIONS=y
CONFIG_SPIRAM_RODATA=y
CONFIG_SPIRAM_PRE_CONFIGURE_MEMORY_PROTECTION=y
CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y
CONFIG_SPIRAM_ALLOW_NOINIT_SEG_EXTERNAL_MEMORY=y
"""


def fixture(text_size=2362206, rodata_size=853544):
    text_start = xip.IROM_BASE + 32
    rodata_start = xip.DROM_BASE + xip.align_up(text_size + 32, xip.PAGE_BYTES) + 32
    rodata_end = rodata_start + 256 + rodata_size
    bss_start = xip.align_up(rodata_end, xip.PAGE_BYTES)
    symbols = dict(zip(xip.SYMBOLS, (
        text_start, text_start + text_size, rodata_start, rodata_end,
        bss_start, bss_start + 25544, bss_start + 25544, bss_start + 25544,
    )))
    sections = {
        ".flash.text": {"address": text_start, "size_bytes": text_size},
        ".flash.appdesc": {"address": rodata_start, "size_bytes": 256},
        ".flash.rodata": {"address": rodata_start + 256, "size_bytes": rodata_size},
        ".dram0.data": {"address": 0x3FC00000, "size_bytes": 27580},
        ".dram0.bss": {"address": 0x3FC10000, "size_bytes": 46568},
        ".ext_ram.bss": {"address": bss_start, "size_bytes": 25544},
        ".ext_ram_noinit": {"address": bss_start + 25544, "size_bytes": 0},
    }
    return xip.read_configuration(CONFIG, 8388608), symbols, sections


class FootprintTests(unittest.TestCase):
    def test_exact_page_boundary_and_neighbors(self):
        start = xip.IROM_BASE + 32
        boundary = xip.IROM_BASE + 3 * xip.PAGE_BYTES
        for offset, pages, shrink, growth in ((-1, 3, 65535, 1), (0, 3, 65536, 0), (1, 4, 1, 65535)):
            with self.subTest(offset=offset):
                result = xip.segment_geometry(start, boundary + offset)
                self.assertEqual((result["pages"], result["shrink_bytes_to_remove_one_page"],
                                  result["growth_bytes_before_next_page"]), (pages, shrink, growth))

    def test_s3_rodata_gap_and_baseline_delta(self):
        current = xip.build_report(*fixture())
        baseline = xip.build_report(*fixture(2353102, 849016))
        delta = xip.compare_baseline(current, baseline)["metric_deltas"]
        self.assertEqual(current["segments"]["instructions"]["shrink_bytes_to_remove_one_page"], 2942)
        self.assertEqual(current["segments"]["rodata"]["shrink_bytes_to_remove_one_page"], 1864)
        self.assertEqual(current["metrics"]["main_psram_region_bytes"], 5020728)
        self.assertEqual(current["metrics"]["reclaimed_rodata_gap_bytes"], 63672)
        self.assertEqual(current["metrics"]["total_psram_region_budget_bytes"], 5084400)
        self.assertEqual(delta["xip_reserved_bytes"], 131072)
        self.assertEqual(delta["main_psram_region_bytes"], -131072)
        self.assertEqual(delta["total_psram_region_budget_bytes"], -70064)

    def test_returning_rodata_page_does_not_add_64k_total(self):
        current = xip.build_report(*fixture())
        smaller = xip.build_report(*fixture(rodata_size=853544 - 1864))
        delta = xip.compare_baseline(smaller, current)["metric_deltas"]
        self.assertEqual(delta["main_psram_region_bytes"], 65536)
        self.assertEqual(delta["total_psram_region_budget_bytes"], 1864)
        self.assertEqual(len(smaller["psram_regions"]), 1)

    def test_no_gap_reclamation_without_protection(self):
        config, symbols, sections = fixture()
        config["memory_protection_preconfigured"] = False
        report = xip.build_report(config, symbols, sections)
        self.assertEqual(report["metrics"]["reclaimed_rodata_gap_bytes"], 0)
        self.assertEqual(len(report["psram_regions"]), 1)

    def test_invalid_inputs_are_rejected(self):
        for text, capacity in ((CONFIG.replace("5.5.3", "5.4.0"), 8388608),
                               (CONFIG.replace('"esp32s3"', '"esp32p4"'), 8388608),
                               (CONFIG.replace("0x10000", "0x8000"), 8388608),
                               (CONFIG.replace("CONFIG_SPIRAM_RODATA=y", "CONFIG_SPIRAM_RODATA=n"), 8388608),
                               (CONFIG + "CONFIG_SPIRAM_ECC_ENABLE=y\n", 8388608),
                               (CONFIG, 0), (CONFIG, 8388607)):
            with self.subTest(text=text, capacity=capacity), self.assertRaises(ValueError):
                xip.read_configuration(text, capacity)
        config, symbols, sections = fixture()
        config["physical_psram_bytes"] = 65536
        with self.assertRaises(ValueError):
            xip.build_report(config, symbols, sections)

    def test_parsers_and_mismatched_map(self):
        symbols = xip.parse_nm("42000020 T _instruction_reserved_start\n00000000 T ignored\n")
        self.assertEqual(symbols, {"_instruction_reserved_start": 0x42000020})
        sections = xip.parse_size(".flash.text 2362206 1107296288\n.debug_info 100 0\n")
        self.assertEqual(sections[".flash.text"]["size_bytes"], 2362206)
        self.assertNotIn(".debug_info", sections)
        xip.check_map(" 0x42000020 _instruction_reserved_start = ABSOLUTE (.)\n", symbols)
        with self.assertRaises(ValueError):
            xip.check_map(" 0x42000024 _instruction_reserved_start = ABSOLUTE (.)\n", symbols)

    def test_baseline_requires_same_physical_capacity(self):
        report = xip.build_report(*fixture())
        other = copy.deepcopy(report)
        other["configuration"]["physical_psram_bytes"] *= 2
        with self.assertRaises(ValueError):
            xip.compare_baseline(report, other)

    def test_malformed_baseline_has_an_explicit_error(self):
        report = xip.build_report(*fixture())
        for invalid in ([], {"schema_version": xip.SCHEMA_VERSION, "scope": xip.SCOPE,
                            "configuration": [], "metrics": []}):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                xip.compare_baseline(report, invalid)


if __name__ == "__main__":
    unittest.main()
