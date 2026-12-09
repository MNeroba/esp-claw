#!/usr/bin/env python3
"""Report ELF-derived ESP32-S3 / ESP-IDF 5.5.3 dual-XIP memory geometry.

Uses Python's standard library and the ESP-IDF toolchain's nm/size. Physical
PSRAM capacity is an explicit input, never inferred from an AUTO configuration.
See tools/README.md for scope, assumptions and baseline comparison examples.
"""

import argparse
import hashlib
import json
import re
import subprocess
from pathlib import Path


SCHEMA_VERSION = 1
SCOPE = "esp32s3-idf-5.5.3-dual-xip"
PAGE_BYTES = 65536
IROM_BASE = 0x42000000
DROM_BASE = 0x3C000000
DROM_END = 0x3E000000
SYMBOLS = (
    "_instruction_reserved_start", "_instruction_reserved_end",
    "_rodata_reserved_start", "_rodata_reserved_end",
    "_ext_ram_bss_start", "_ext_ram_bss_end",
    "_ext_ram_noinit_start", "_ext_ram_noinit_end",
)
SECTION_NAMES = (
    ".flash.text", ".flash.appdesc", ".flash.rodata", ".flash.rodata_noload",
    ".dram0.data", ".dram0.bss", ".noinit", ".ext_ram.dummy",
    ".ext_ram.bss", ".ext_ram_noinit",
)


def align_up(value, alignment):
    return (value + alignment - 1) // alignment * alignment


def read_configuration(text, physical_psram_bytes):
    version = re.search(r"\(ESP-IDF\) (\S+) Project Configuration", text)
    values = dict(re.findall(r"^(CONFIG_[A-Z0-9_]+)=(.*)$", text, re.MULTILINE))
    if not version or version.group(1) != "5.5.3":
        raise ValueError("unsupported SDK: sdkconfig must identify ESP-IDF 5.5.3")
    if values.get("CONFIG_IDF_TARGET") != '"esp32s3"':
        raise ValueError("unsupported target: only ESP32-S3 is modeled")
    if int(values.get("CONFIG_MMU_PAGE_SIZE", "0"), 0) != PAGE_BYTES:
        raise ValueError("unsupported MMU page size: expected 64 KiB")
    for name in ("CONFIG_SPIRAM", "CONFIG_SPIRAM_FETCH_INSTRUCTIONS", "CONFIG_SPIRAM_RODATA"):
        if values.get(name) != "y":
            raise ValueError(f"unsupported configuration: {name}=y is required")
    if values.get("CONFIG_SPIRAM_ECC_ENABLE") == "y":
        raise ValueError("PSRAM ECC capacity reduction is not modeled")
    if physical_psram_bytes <= 0 or physical_psram_bytes % PAGE_BYTES:
        raise ValueError("physical PSRAM bytes must be a positive multiple of 65536")
    if physical_psram_bytes > DROM_END - DROM_BASE:
        raise ValueError("physical PSRAM exceeds the modeled ESP32-S3 virtual range")
    return {
        "target": "esp32s3", "idf_version": "5.5.3",
        "page_bytes": PAGE_BYTES, "physical_psram_bytes": physical_psram_bytes,
        "memory_protection_preconfigured": values.get("CONFIG_SPIRAM_PRE_CONFIGURE_MEMORY_PROTECTION") == "y",
        "external_bss_enabled": values.get("CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY") == "y",
        "external_noinit_enabled": values.get("CONFIG_SPIRAM_ALLOW_NOINIT_SEG_EXTERNAL_MEMORY") == "y",
    }


def parse_nm(text):
    return {match[2]: int(match[0], 16) for match in
            re.findall(r"^([0-9a-fA-F]+)\s+(\S)\s+(\S+)\s*$", text, re.MULTILINE)
            if match[2] in SYMBOLS}


def parse_size(text):
    sections = {}
    for name, size, address in re.findall(r"^(\.\S+)\s+(\d+)\s+(\d+)\s*$", text, re.MULTILINE):
        if name in SECTION_NAMES or name.startswith(".iram0."):
            sections[name] = {"size_bytes": int(size), "address": int(address)}
    return sections


def check_map(text, symbols):
    mapped = {name: int(address, 16) for address, name in
              re.findall(r"^\s*0x([0-9a-fA-F]+)\s+(\w+)\s*=", text, re.MULTILINE)
              if name in SYMBOLS}
    for name, address in symbols.items():
        if mapped.get(name) != address:
            raise ValueError(f"map/ELF mismatch or missing map symbol: {name}")


def segment_geometry(start, end):
    if end <= start:
        raise ValueError("empty or reversed XIP segment")
    mapped_start = start // PAGE_BYTES * PAGE_BYTES
    mapped_end = align_up(end, PAGE_BYTES)
    previous_end = mapped_end - PAGE_BYTES
    return {
        "start": start, "end_exclusive": end,
        "mapped_start": mapped_start, "mapped_end_exclusive": mapped_end,
        "pages": (mapped_end - mapped_start) // PAGE_BYTES,
        "reserved_bytes": mapped_end - mapped_start,
        "growth_bytes_before_next_page": mapped_end - end,
        "shrink_bytes_to_remove_one_page": end - previous_end if previous_end >= start else None,
        "word_aligned_tail_gap_bytes": mapped_end - align_up(end, 4),
    }


def build_report(configuration, symbols, sections):
    def symbol(name):
        if name not in symbols:
            raise ValueError(f"required ELF symbol is missing: {name}")
        return symbols[name]

    def section_size(name):
        return sections.get(name, {}).get("size_bytes", 0)

    for name in (".flash.text", ".flash.appdesc", ".flash.rodata", ".dram0.data", ".dram0.bss"):
        if name not in sections:
            raise ValueError(f"required ELF section is missing: {name}")
    text = segment_geometry(symbol("_instruction_reserved_start"), symbol("_instruction_reserved_end"))
    rodata = segment_geometry(symbol("_rodata_reserved_start"), symbol("_rodata_reserved_end"))
    if text["mapped_start"] != IROM_BASE or text["start"] != sections[".flash.text"]["address"]:
        raise ValueError("unsupported instruction mapping layout")
    if text["end_exclusive"] != text["start"] + section_size(".flash.text"):
        raise ValueError("instruction symbols do not match .flash.text")
    if rodata["mapped_start"] != DROM_BASE + text["reserved_bytes"]:
        raise ValueError("unsupported rodata layout: expected standard ESP32-S3 linker placement")
    if rodata["start"] != sections[".flash.appdesc"]["address"] or rodata["end_exclusive"] != (
            sections[".flash.rodata"]["address"] + section_size(".flash.rodata")):
        raise ValueError("rodata symbols do not match the ELF sections")

    # IDF 5.5.3 esp_psram.c subtracts whole XIP pages and the external static
    # span, then registers the remaining main region. On S3, instruction gaps
    # cannot be writable heaps. A rodata tail may be added as a separate pool.
    mapped_start = rodata["mapped_end_exclusive"]
    static_end = mapped_start
    for flag, start_name, end_name, section_name in (
            ("external_bss_enabled", "_ext_ram_bss_start", "_ext_ram_bss_end", ".ext_ram.bss"),
            ("external_noinit_enabled", "_ext_ram_noinit_start", "_ext_ram_noinit_end", ".ext_ram_noinit")):
        if configuration[flag]:
            start, end = symbol(start_name), symbol(end_name)
            if start != static_end or end < start or end - start != section_size(section_name):
                raise ValueError(f"unsupported external static layout: {section_name}")
            static_end = end
        elif section_size(section_name):
            raise ValueError(f"sdkconfig disagrees with ELF: {section_name} is nonempty")
    reserved = text["reserved_bytes"] + rodata["reserved_bytes"]
    mapped_end = mapped_start + configuration["physical_psram_bytes"] - reserved
    if mapped_end > DROM_END or mapped_end <= static_end:
        raise ValueError("provided physical PSRAM does not fit the modeled ELF layout")
    main_bytes = mapped_end - static_end
    reclaimed = rodata["word_aligned_tail_gap_bytes"] if configuration["memory_protection_preconfigured"] else 0
    regions = [{"name": "main", "start": static_end, "end_exclusive": mapped_end, "size_bytes": main_bytes}]
    if reclaimed:
        regions.append({"name": "rodata_alignment_gap", "start": align_up(rodata["end_exclusive"], 4),
                        "end_exclusive": mapped_start, "size_bytes": reclaimed})
    metrics = {
        "flash_text_bytes": section_size(".flash.text"),
        "flash_rodata_bytes": section_size(".flash.rodata"),
        "flash_appdesc_bytes": section_size(".flash.appdesc"),
        "internal_data_bytes": section_size(".dram0.data"),
        "internal_bss_bytes": section_size(".dram0.bss"),
        "internal_noinit_bytes": section_size(".noinit"),
        "iram_bytes": sum(value["size_bytes"] for name, value in sections.items() if name.startswith(".iram0.")),
        "external_bss_bytes": section_size(".ext_ram.bss"),
        "external_noinit_bytes": section_size(".ext_ram_noinit"),
        "instruction_pages": text["pages"], "rodata_pages": rodata["pages"],
        "xip_reserved_bytes": reserved, "main_psram_region_bytes": main_bytes,
        "reclaimed_rodata_gap_bytes": reclaimed,
        "total_psram_region_budget_bytes": main_bytes + reclaimed,
    }
    return {
        "schema_version": SCHEMA_VERSION, "scope": SCOPE,
        "configuration": configuration, "sections": sections, "metrics": metrics,
        "segments": {"instructions": text, "rodata": rodata}, "psram_regions": regions,
        "limitations": [
            "Physical PSRAM capacity is supplied by the caller, not detected from hardware.",
            "Region budgets precede allocator metadata and boot/runtime allocations; these are not free/minimum/largest-block measurements.",
            "Gap reclamation assumes successful SDK initialization and heap registration; separate pools cannot satisfy one combined allocation.",
            "The virtual .ext_ram.dummy section is not an additional physical allocation.",
        ],
    }


def compare_baseline(report, baseline):
    if not isinstance(baseline, dict) or baseline.get("schema_version") != SCHEMA_VERSION or baseline.get("scope") != SCOPE:
        raise ValueError("unsupported baseline schema/scope")
    previous_configuration = baseline.get("configuration")
    previous = baseline.get("metrics")
    if not isinstance(previous_configuration, dict) or not isinstance(previous, dict):
        raise ValueError("baseline configuration/metrics must be JSON objects")
    for field in ("target", "idf_version", "page_bytes", "physical_psram_bytes"):
        if previous_configuration.get(field) != report["configuration"][field]:
            raise ValueError(f"baseline configuration differs: {field}")
    for key in report["metrics"]:
        if not isinstance(previous.get(key), int) or isinstance(previous[key], bool) or previous[key] < 0:
            raise ValueError(f"baseline metric is missing or invalid: {key}")
    return {
        "metric_deltas": {key: value - previous[key] for key, value in report["metrics"].items()},
        "configuration_changes": {
            key: {"before": previous_configuration.get(key), "after": value}
            for key, value in report["configuration"].items() if previous_configuration.get(key) != value
        },
    }


def run_tool(command):
    try:
        result = subprocess.run(command, check=True, capture_output=True, text=True, timeout=60)
    except FileNotFoundError as error:
        raise ValueError(f"tool not found: {command[0]}; export ESP-IDF or set --tool-prefix") from error
    except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
        raise ValueError(f"tool failed: {command[0]}: {getattr(error, 'stderr', '')}") from error
    return result.stdout


def file_identity(path):
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return {"path": str(path.resolve()), "sha256": digest.hexdigest()}


def render_text(report):
    config = report["configuration"]
    lines = [f"ESP32-S3 / ESP-IDF 5.5.3 dual XIP; page {config['page_bytes']:,} B",
             f"Physical PSRAM input: {config['physical_psram_bytes']:,} B",
             "Build-time geometry only: before allocator metadata and runtime allocations.", "",
             "Metric                                      Current          Delta"]
    changes = report.get("comparison", {}).get("metric_deltas", {})
    for name, value in report["metrics"].items():
        delta = f"{changes[name]:+,}" if name in changes else "-"
        lines.append(f"{name:40} {value:>12,} {delta:>14}")
    for name, segment in report["segments"].items():
        shrink = segment["shrink_bytes_to_remove_one_page"]
        lines.extend(["", f"{name}: 0x{segment['start']:08x} .. 0x{segment['end_exclusive']:08x} (exclusive)",
                      f"  shrink to remove one page: {shrink if shrink is not None else 'unavailable'} B; "
                      f"growth before the next page: {segment['growth_bytes_before_next_page']:,} B"])
    lines.extend(["", "PSRAM regions before allocator metadata (ends exclusive):"])
    for region in report["psram_regions"]:
        lines.append(f"  {region['name']}: 0x{region['start']:08x} .. 0x{region['end_exclusive']:08x}; {region['size_bytes']:,} B")
    if report.get("comparison", {}).get("configuration_changes"):
        lines.extend(["", "Configuration changes: " + json.dumps(report["comparison"]["configuration_changes"], sort_keys=True)])
    lines.extend(["", *report["limitations"]])
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", required=True, type=Path)
    parser.add_argument("--sdkconfig", required=True, type=Path)
    parser.add_argument("--psram-bytes", required=True, type=lambda value: int(value, 0),
                        help="explicit physical capacity, e.g. 8388608; AUTO is not a capacity")
    parser.add_argument("--map", type=Path, help="optional map; cross-checks its layout symbols against the ELF")
    parser.add_argument("--tool-prefix", default="xtensa-esp32s3-elf-", help="SDK binutils prefix, optionally with its directory")
    parser.add_argument("--baseline", type=Path, help="previous JSON report from this tool")
    parser.add_argument("--format", choices=("text", "json"), default="text")
    args = parser.parse_args()
    try:
        configuration = read_configuration(args.sdkconfig.read_text(), args.psram_bytes)
        symbols = parse_nm(run_tool([args.tool_prefix + "nm", "--defined-only", str(args.elf)]))
        sections = parse_size(run_tool([args.tool_prefix + "size", "-A", "-d", str(args.elf)]))
        if args.map:
            check_map(args.map.read_text(), symbols)
        report = build_report(configuration, symbols, sections)
        report["inputs"] = {"elf": file_identity(args.elf), "sdkconfig": file_identity(args.sdkconfig)}
        if args.map:
            report["inputs"]["map"] = file_identity(args.map)
        if args.baseline:
            report["comparison"] = compare_baseline(report, json.loads(args.baseline.read_text()))
            report["comparison"]["baseline"] = file_identity(args.baseline)
    except (OSError, ValueError, TypeError) as error:
        parser.error(str(error))
    print(json.dumps(report, indent=2, sort_keys=True) if args.format == "json" else render_text(report))


if __name__ == "__main__":
    main()
