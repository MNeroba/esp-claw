#!/usr/bin/env python3
"""Host regression for deterministic edge_agent partition selection.

Run from the repository root:

    python3 tools/tests/partition_defaults/run_tests.py

The suite drives the real CMake helper with ``cmake -P`` against disposable
sdkconfig fixtures (no ESP-IDF build, no device) and exercises the companion
migration/verification helper directly, including synthetic partition-table
binaries produced from the real CSV layouts.
"""

from __future__ import annotations

import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import textwrap
import unittest

ROOT = Path(__file__).resolve().parents[3]
APP = ROOT / 'application' / 'edge_agent'
HELPER = APP / 'tools' / 'cmake' / 'flash_partition_defaults.cmake'
SCRIPT = APP / 'tools' / 'cmake' / 'partition_defaults.py'
CMAKE = shutil.which('cmake')

BOARD_DEFAULTS_REL = Path('components/gen_bmgr_codes/board_manager.defaults')

# Expected 16MB layout from application/edge_agent/partitions_16MB.csv.
LAYOUT_16MB = [
    ('nvs', 1, 0x02, 0xA000, 0x6000, 0),
    ('otadata', 1, 0x00, 0x10000, 0x2000, 0),
    ('phy_init', 1, 0x01, 0x12000, 0x1000, 0),
    ('ota_0', 0, 0x10, 0x20000, 5 * 1024 * 1024, 0),
    ('ota_1', 0, 0x11, 0x520000, 5 * 1024 * 1024, 0),
    ('system', 1, 0x81, 0xA20000, 2600 * 1024, 0),
    ('storage', 1, 0x81, 0xCAA000, 3 * 1024 * 1024, 0),
]
LAYOUT_8MB = [
    ('nvs', 1, 0x02, 0xA000, 0x6000, 0),
    ('otadata', 1, 0x00, 0x10000, 0x2000, 0),
    ('phy_init', 1, 0x01, 0x12000, 0x1000, 0),
    ('ota_0', 0, 0x10, 0x20000, 3800 * 1024, 0),
    ('system', 1, 0x81, 0x3D6000, 2600 * 1024, 0),
    ('storage', 1, 0x81, 0x660000, 1664 * 1024, 0),
]


def run(command, cwd=None):
    return subprocess.run(
        [str(item) for item in command],
        cwd=str(cwd) if cwd else None,
        capture_output=True,
        text=True,
    )


def make_partition_binary(entries, md5=True, end_marker=True):
    """Pack entries like ESP-IDF gen_esp32part.py writes them."""
    payload = b''
    for name, partition_type, subtype, offset, size, flags in entries:
        payload += struct.pack(
            '<2sBBLL16sL',
            b'\xaa\x50',
            partition_type,
            subtype,
            offset,
            size,
            name.encode('utf-8')[:16].ljust(16, b'\x00'),
            flags,
        )
    if md5:
        payload += b'\xeb\xeb' + b'\xff' * 14 + hashlib.md5(payload).digest()
    if end_marker:
        payload += b'\xff' * 32
    return payload


def managed_values(text):
    values = {}
    for line in text.splitlines():
        match = re.match(r'^CONFIG_([A-Za-z0-9_]+)=(.*)$', line)
        if match:
            values['CONFIG_' + match.group(1)] = match.group(2)
        else:
            match = re.match(r'^# CONFIG_([A-Za-z0-9_]+) is not set$', line)
            if match:
                values['CONFIG_' + match.group(1)] = 'n'
    return values


class Fixture:
    """Disposable edge_agent-shaped project for cmake -P."""

    def __init__(self, root, flash_size=16, board_offset='0x9000',
                 board_filename=None, board_name='esp32_s3_n16r8',
                 copy_csv=True):
        self.root = Path(root)
        self.project = self.root / 'project'
        self.build = self.project / 'build'
        self.project.mkdir(parents=True)
        self.build.mkdir(parents=True)
        self.flash_size = flash_size
        self.board_offset = board_offset
        self.board_filename = board_filename
        self.board_name = board_name
        board_dir = self.project / BOARD_DEFAULTS_REL.parent
        board_dir.mkdir(parents=True)
        self.board_defaults = self.project / BOARD_DEFAULTS_REL
        self._write_board_defaults()
        (self.project / 'sdkconfig.defaults').write_text(
            '# project defaults fixture\nCONFIG_FIXTURE_DEFAULTS=y\n', encoding='utf-8')
        if copy_csv:
            shutil.copyfile(
                APP / ('partitions_%dMB.csv' % flash_size),
                self.project / ('partitions_%dMB.csv' % flash_size))

    def _write_board_defaults(self):
        lines = [
            '# generated board defaults fixture',
            'CONFIG_ESP_BOARD_NAME="%s"' % self.board_name,
            'CONFIG_ESPTOOLPY_FLASHSIZE_%dMB=y' % self.flash_size,
        ]
        if self.board_offset:
            lines.append('CONFIG_PARTITION_TABLE_OFFSET=%s' % self.board_offset)
        if self.board_filename:
            lines.append('CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="%s"'
                         % self.board_filename)
        self.board_defaults.write_text('\n'.join(lines) + '\n', encoding='utf-8')

    def sdkconfig_path(self):
        return self.project / 'sdkconfig'

    def write_sdkconfig(self, text, newline='\n'):
        if newline != '\n':
            text = text.replace('\n', newline)
        self.sdkconfig_path().write_bytes(text.encode('utf-8'))

    def write_wrapper(self, extra=''):
        wrapper = self.root / 'wrapper.cmake'
        wrapper.write_text(textwrap.dedent('''\
            set(EDGE_AGENT_PARTITION_PROJECT_DIR "${PROJECT_DIR}")
            set(EDGE_AGENT_PARTITION_BUILD_DIR "${BUILD_DIR}")
            set(EDGE_AGENT_PARTITION_BOARD_DEFAULTS "${BOARD_DEFAULTS}")
            include("${HELPER}")
            message(STATUS "FIXTURE_DEFAULTS=${SDKCONFIG_DEFAULTS}")
            ''') + extra, encoding='utf-8')
        return wrapper

    def run_helper(self, extra=''):
        wrapper = self.write_wrapper(extra)
        return run([CMAKE,
                    '-DPROJECT_DIR=%s' % self.project,
                    '-DBUILD_DIR=%s' % self.build,
                    '-DBOARD_DEFAULTS=%s' % self.board_defaults,
                    '-DHELPER=%s' % HELPER,
                    '-P', wrapper])

    def defaults_fragment(self):
        return (self.build / 'edge_agent_partition_auto.defaults').read_text(encoding='utf-8')


class CmakeHelperTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='edge-agent-partition-')
        self.addCleanup(self.tmp.cleanup)
        self.work = Path(self.tmp.name)
        self._case = 0

    def fixture(self, **kwargs):
        self._case += 1
        return Fixture(self.work / ('case-%d' % self._case), **kwargs)

    def assert_helper_ok(self, result):
        self.assertEqual(result.returncode, 0, msg=result.stdout + result.stderr)
        return result

    def assert_helper_fails(self, result, *needles):
        self.assertNotEqual(result.returncode, 0, msg=result.stdout + result.stderr)
        output = result.stdout + result.stderr
        for needle in needles:
            self.assertIn(needle, output)
        return result

    def test_fresh_config_uses_board_flash_size_and_leaves_sdkconfig_absent(self):
        fixture = self.fixture()
        result = self.assert_helper_ok(fixture.run_helper())
        self.assertFalse(fixture.sdkconfig_path().exists())
        fragment = fixture.defaults_fragment()
        self.assertIn('CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y\n', fragment)
        self.assertIn('# CONFIG_ESPTOOLPY_FLASHSIZE_8MB is not set\n', fragment)
        self.assertIn('CONFIG_PARTITION_TABLE_CUSTOM=y\n', fragment)
        self.assertIn('CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_16MB.csv"\n',
                      fragment)
        self.assertIn('CONFIG_PARTITION_TABLE_OFFSET=0x9000\n', fragment)
        self.assertIn('Partition table auto-selected: partitions_16MB.csv', result.stdout)
        defaults = re.search(r'FIXTURE_DEFAULTS=(.*)', result.stdout).group(1).strip()
        self.assertTrue(defaults.endswith(str(fixture.build
                                              / 'edge_agent_partition_auto.defaults')))

    def test_reused_config_is_migrated_at_beginning_middle_and_end(self):
        cases = {
            'beginning': (
                'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_8MB.csv"\n'
                'CONFIG_ESPTOOLPY_FLASHSIZE="8MB"\n'
                'CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y\n'
                'CONFIG_UNRELATED_BEGIN=y\n'
                'CONFIG_PARTITION_TABLE_FILENAME="partitions_8MB.csv"\n'
                'CONFIG_PARTITION_TABLE_OFFSET=0x8000\n' + '\n'.join(
                    'CONFIG_FILLER_%d=y' % index for index in range(10)) + '\n'),
            'middle': (
                'CONFIG_UNRELATED_TOP=y\n# keep this comment\n\n'
                'CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y\n'
                'CONFIG_PARTITION_TABLE_SINGLE_APP=y\n'
                'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_8MB.csv"\n'
                'CONFIG_UNRELATED_MIDDLE="value with spaces"\n'
                'CONFIG_PARTITION_TABLE_FILENAME="partitions_8MB.csv"\n'
                'CONFIG_UNRELATED_BOTTOM=y\n'),
            'end': (
                'CONFIG_UNRELATED_TOP=y\n'
                'CONFIG_UNRELATED_BOTTOM=y\n'
                'CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y\n'
                'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_8MB.csv"\n'
                'CONFIG_PARTITION_TABLE_FILENAME="partitions_8MB.csv"'),
        }
        for label, text in cases.items():
            with self.subTest(position=label):
                fixture = self.fixture()
                fixture.write_sdkconfig(text)
                original_unrelated = [line for line in text.splitlines()
                                      if line and not line.startswith('CONFIG_PARTITION_')
                                      and not line.startswith('CONFIG_ESPTOOLPY_')
                                      and not line.startswith('# keep this comment')]
                self.assert_helper_ok(fixture.run_helper())
                migrated = fixture.sdkconfig_path().read_text(encoding='utf-8')
                values = managed_values(migrated)
                self.assertEqual(values['CONFIG_ESPTOOLPY_FLASHSIZE'], '"16MB"')
                self.assertEqual(values['CONFIG_ESPTOOLPY_FLASHSIZE_16MB'], 'y')
                self.assertEqual(values['CONFIG_ESPTOOLPY_FLASHSIZE_8MB'], 'n')
                self.assertEqual(values['CONFIG_PARTITION_TABLE_CUSTOM'], 'y')
                self.assertEqual(values['CONFIG_PARTITION_TABLE_CUSTOM_FILENAME'],
                                 '"partitions_16MB.csv"')
                self.assertEqual(values['CONFIG_PARTITION_TABLE_FILENAME'],
                                 '"partitions_16MB.csv"')
                self.assertEqual(values['CONFIG_PARTITION_TABLE_OFFSET'], '0x9000')
                self.assertNotIn('partitions_8MB.csv', migrated)
                self.assertEqual(migrated.count('CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y'), 1)
                self.assertEqual(migrated.count('CONFIG_PARTITION_TABLE_CUSTOM=y'), 1)
                for line in original_unrelated:
                    self.assertIn(line, migrated)

                before = fixture.sdkconfig_path().read_bytes()
                rerun = self.assert_helper_ok(fixture.run_helper())
                self.assertIn('already consistent', rerun.stdout)
                self.assertEqual(before, fixture.sdkconfig_path().read_bytes())

    def test_crlf_is_preserved_and_migration_is_idempotent(self):
        fixture = self.fixture()
        fixture.write_sdkconfig(
            '# CRLF comment\n'
            'CONFIG_UNRELATED_ONE=y\n'
            'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_8MB.csv"\n'
            'CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y\n'
            'CONFIG_PARTITION_TABLE_FILENAME="partitions_8MB.csv"\n'
            'CONFIG_UNRELATED_TWO="two"\n',
            newline='\r\n')
        self.assert_helper_ok(fixture.run_helper())
        data = fixture.sdkconfig_path().read_bytes()
        self.assertIn(b'CONFIG_UNRELATED_ONE=y\r\n', data)
        self.assertIn(b'CONFIG_UNRELATED_TWO="two"\r\n', data)
        self.assertIn(b'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_16MB.csv"\r\n',
                      data)
        self.assertIn(b'CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y\r\n', data)
        self.assertNotIn(b'\n', data.replace(b'\r\n', b''))
        self.assertNotIn(b'\r', data.replace(b'\r\n', b''))
        before = data
        self.assert_helper_ok(fixture.run_helper())
        self.assertEqual(before, fixture.sdkconfig_path().read_bytes())

    def test_crlf_sdkconfig_without_trailing_newline_gets_new_line_style(self):
        fixture = self.fixture()
        fixture.write_sdkconfig(
            'CONFIG_UNRELATED=y\n'
            'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_8MB.csv"',
            newline='\r\n')
        self.assert_helper_ok(fixture.run_helper())
        data = fixture.sdkconfig_path().read_bytes()
        self.assertIn(b'CONFIG_UNRELATED=y\r\n', data)
        self.assertIn(b'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_16MB.csv"\r\n',
                      data)
        self.assertNotIn(b'\n', data.replace(b'\r\n', b''))
        self.assertNotIn(b'\r', data.replace(b'\r\n', b''))

    def test_verify_effective_config_accepts_correct_selection(self):
        fixture = self.fixture()
        effective = fixture.project / 'effective_sdkconfig'
        effective.write_text(textwrap.dedent('''\
            CONFIG_ESPTOOLPY_FLASHSIZE="16MB"
            CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
            # CONFIG_ESPTOOLPY_FLASHSIZE_8MB is not set
            CONFIG_PARTITION_TABLE_CUSTOM=y
            CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_16MB.csv"
            CONFIG_PARTITION_TABLE_FILENAME="partitions_16MB.csv"
            CONFIG_PARTITION_TABLE_OFFSET=0x9000
            '''), encoding='utf-8')
        result = self.assert_helper_ok(fixture.run_helper(
            'set(EDGE_AGENT_PARTITION_SDKCONFIG "%s")\n'
            'edge_agent_verify_partition_defaults()\n' % effective))
        self.assertIn('Partition configuration OK: 16MB flash', result.stdout)

    def test_verify_effective_config_rejects_stale_filename(self):
        fixture = self.fixture()
        effective = fixture.project / 'effective_sdkconfig'
        effective.write_text(textwrap.dedent('''\
            CONFIG_ESPTOOLPY_FLASHSIZE="16MB"
            CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
            CONFIG_PARTITION_TABLE_CUSTOM=y
            CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_8MB.csv"
            CONFIG_PARTITION_TABLE_FILENAME="partitions_8MB.csv"
            CONFIG_PARTITION_TABLE_OFFSET=0x9000
            '''), encoding='utf-8')
        result = self.assert_helper_fails(fixture.run_helper(
            'set(EDGE_AGENT_PARTITION_SDKCONFIG "%s")\n'
            'edge_agent_verify_partition_defaults()\n' % effective),
            'does not match selected', 'partitions_8MB.csv',
            'partitions_16MB.csv')
        self.assertIn('The build was stopped before packaging', result.stderr)

    def test_board_defaults_filename_mismatch_fails(self):
        fixture = self.fixture(flash_size=16, board_filename='partitions_8MB.csv')
        self.assert_helper_fails(fixture.run_helper(),
                                 'names partition', 'partitions_8MB.csv',
                                 'partitions_16MB.csv')

    def test_missing_board_defaults_fails_with_instruction(self):
        fixture = self.fixture()
        fixture.board_defaults.unlink()
        self.assert_helper_fails(fixture.run_helper(),
                                 'No generated board defaults', 'idf.py bmgr')

    def test_missing_partition_file_fails(self):
        fixture = self.fixture(copy_csv=False)
        self.assert_helper_fails(fixture.run_helper(),
                                 'Expected partition file', 'partitions_16MB.csv',
                                 'does not exist')

    def test_ambiguous_or_unsupported_flash_size_fails(self):
        fixture = self.fixture()
        fixture.board_defaults.write_text(
            'CONFIG_ESP_BOARD_NAME="esp32_s3_n16r8"\n'
            'CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y\n'
            'CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y\n', encoding='utf-8')
        self.assert_helper_fails(fixture.run_helper(), 'ambiguous')

        fixture = self.fixture(flash_size=64, copy_csv=False)
        self.assert_helper_fails(fixture.run_helper(), 'supported flash size')


class MigrationCliTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='edge-agent-migrate-')
        self.addCleanup(self.tmp.cleanup)
        self.work = Path(self.tmp.name)

    def migrate(self, sdkconfig, flash_size=16, filename='partitions_16MB.csv',
                offset='0x9000', extra=None):
        command = [sys.executable, SCRIPT, 'migrate', '--sdkconfig', sdkconfig,
                   '--flash-size-mb', str(flash_size), '--partition-filename', filename]
        if offset:
            command.extend(['--partition-offset', offset])
        if extra:
            command.extend(extra)
        return run(command)

    def test_only_managed_lines_change_and_order_is_preserved(self):
        sdkconfig = self.work / 'sdkconfig'
        original = (
            '# top comment\n'
            'CONFIG_A=y\n'
            'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_8MB.csv"\n'
            'CONFIG_B="b"\n'
            'CONFIG_PARTITION_TABLE_FILENAME="partitions_8MB.csv"\n'
            'CONFIG_C=123\n'
        )
        sdkconfig.write_text(original, encoding='utf-8')
        result = run([sys.executable, SCRIPT, 'migrate', '--sdkconfig', sdkconfig,
                      '--flash-size-mb', '16', '--partition-filename',
                      'partitions_16MB.csv', '--partition-offset', '0x9000'])
        self.assertEqual(result.returncode, 0, msg=result.stdout + result.stderr)
        migrated = sdkconfig.read_text(encoding='utf-8')
        self.assertLess(migrated.index('CONFIG_A=y'), migrated.index('CONFIG_B="b"'))
        self.assertLess(migrated.index('CONFIG_B="b"'), migrated.index('CONFIG_C=123'))
        self.assertIn('# top comment\n', migrated)
        self.assertFalse(re.search(r'^CONFIG_ESPTOOLPY_FLASHSIZE_\d+MB=y$', migrated))
        values = managed_values(migrated)
        self.assertEqual(values['CONFIG_ESPTOOLPY_FLASHSIZE_16MB'], 'y')
        self.assertEqual(values['CONFIG_PARTITION_TABLE_CUSTOM_FILENAME'],
                         '"partitions_16MB.csv"')

    def test_dry_run_does_not_write(self):
        sdkconfig = self.work / 'sdkconfig'
        original = 'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_8MB.csv"\n'
        sdkconfig.write_text(original, encoding='utf-8')
        result = self.migrate(sdkconfig, extra=['--dry-run'])
        self.assertEqual(result.returncode, 0, msg=result.stdout + result.stderr)
        self.assertIn('would update', result.stdout)
        self.assertEqual(original, sdkconfig.read_text(encoding='utf-8'))

    def test_bom_and_no_final_newline_are_preserved_when_no_append_is_needed(self):
        sdkconfig = self.work / 'sdkconfig'
        content = textwrap.dedent('''\
            CONFIG_ESPTOOLPY_FLASHSIZE="16MB"
            CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
            CONFIG_PARTITION_TABLE_CUSTOM=y
            CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_16MB.csv"
            CONFIG_PARTITION_TABLE_FILENAME="partitions_16MB.csv"
            CONFIG_PARTITION_TABLE_OFFSET=0x9000''')
        sdkconfig.write_bytes(b'\xef\xbb\xbf' + content.encode('utf-8'))
        result = self.migrate(sdkconfig)
        self.assertEqual(result.returncode, 0, msg=result.stdout + result.stderr)
        self.assertIn('already consistent', result.stdout)
        self.assertEqual(b'\xef\xbb\xbf' + content.encode('utf-8'), sdkconfig.read_bytes())


class VerifierCliTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='edge-agent-verify-')
        self.addCleanup(self.tmp.cleanup)
        self.work = Path(self.tmp.name)
        self.csv = APP / 'partitions_16MB.csv'
        self.sdkconfig = self.work / 'sdkconfig'
        self.sdkconfig.write_text(textwrap.dedent('''\
            CONFIG_ESPTOOLPY_FLASHSIZE="16MB"
            CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
            # CONFIG_ESPTOOLPY_FLASHSIZE_8MB is not set
            CONFIG_PARTITION_TABLE_CUSTOM=y
            CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_16MB.csv"
            CONFIG_PARTITION_TABLE_FILENAME="partitions_16MB.csv"
            CONFIG_PARTITION_TABLE_OFFSET=0x9000
            '''), encoding='utf-8')

    def verify(self, *, flash_size=16, filename='partitions_16MB.csv', offset='0x9000',
               csv_path=None, bin_path=None, sdkconfig=None):
        command = [sys.executable, SCRIPT, 'verify',
                   '--sdkconfig', sdkconfig or self.sdkconfig,
                   '--flash-size-mb', str(flash_size),
                   '--partition-filename', filename]
        if offset:
            command.extend(['--partition-offset', offset])
        if csv_path:
            command.extend(['--partition-csv', csv_path])
        if bin_path:
            command.extend(['--partition-bin', bin_path])
        return run(command)

    def test_correct_effective_config_and_csv_pass(self):
        result = self.verify(csv_path=self.csv)
        self.assertEqual(result.returncode, 0, msg=result.stdout + result.stderr)
        self.assertIn('Partition configuration OK: 16MB flash', result.stdout)
        self.assertIn('7 entries', result.stdout)

    def test_wrong_flash_size_is_rejected(self):
        result = self.verify(flash_size=8, csv_path=self.csv)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('effective flash size selection', result.stderr)

    def test_wrong_custom_filename_is_rejected(self):
        result = self.verify(filename='partitions_8MB.csv', csv_path=self.csv)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('CONFIG_PARTITION_TABLE_CUSTOM_FILENAME', result.stderr)

    def test_wrong_table_choice_is_rejected(self):
        self.sdkconfig.write_text(textwrap.dedent('''\
            CONFIG_ESPTOOLPY_FLASHSIZE="16MB"
            CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
            CONFIG_PARTITION_TABLE_SINGLE_APP=y
            CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_16MB.csv"
            CONFIG_PARTITION_TABLE_FILENAME="partitions_16MB.csv"
            CONFIG_PARTITION_TABLE_OFFSET=0x9000
            '''), encoding='utf-8')
        result = self.verify(csv_path=self.csv)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('CONFIG_PARTITION_TABLE_CUSTOM', result.stderr)
        self.assertIn('CONFIG_PARTITION_TABLE_SINGLE_APP', result.stderr)

    def test_wrong_offset_is_rejected(self):
        result = self.verify(offset='0x8000', csv_path=self.csv)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('CONFIG_PARTITION_TABLE_OFFSET', result.stderr)

    def test_matching_binary_passes(self):
        binary = self.work / 'partition-table.bin'
        binary.write_bytes(make_partition_binary(LAYOUT_16MB))
        result = self.verify(csv_path=self.csv, bin_path=binary)
        self.assertEqual(result.returncode, 0, msg=result.stdout + result.stderr)
        self.assertIn('binary verified', result.stdout)

    def test_binary_from_wrong_layout_is_rejected(self):
        binary = self.work / 'partition-table.bin'
        binary.write_bytes(make_partition_binary(LAYOUT_8MB))
        result = self.verify(csv_path=self.csv, bin_path=binary)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('partition entries', result.stderr)
        self.assertIn('binary size', result.stderr)

    def test_corrupt_binary_md5_is_rejected(self):
        binary = self.work / 'partition-table.bin'
        data = bytearray(make_partition_binary(LAYOUT_16MB))
        data[-33] ^= 0xFF  # first byte of the stored MD5 (just before the end marker)
        binary.write_bytes(bytes(data))
        result = self.verify(csv_path=self.csv, bin_path=binary)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('MD5', result.stderr)

    def test_missing_binary_is_rejected(self):
        result = self.verify(csv_path=self.csv, bin_path=self.work / 'missing.bin')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('partition binary not found', result.stderr)

    def test_layout_beyond_flash_is_rejected(self):
        csv_path = self.work / 'too_large.csv'
        csv_path.write_text(
            '# Name,Type,SubType,Offset,Size\n'
            'nvs,data,nvs,0xA000,0x6000\n'
            'storage,data,fat,0xCAA000,4M\n', encoding='utf-8')
        result = self.verify(csv_path=csv_path)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('beyond the 16MB flash limit', result.stderr)

    def test_layout_overlapping_table_is_rejected(self):
        csv_path = self.work / 'overlap.csv'
        csv_path.write_text(
            '# Name,Type,SubType,Offset,Size\n'
            'nvs,data,nvs,0x9000,0x6000\n', encoding='utf-8')
        result = self.verify(csv_path=csv_path)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('overlaps the partition table', result.stderr)


@unittest.skipUnless(CMAKE, 'cmake is required for the helper regression')
class CMakeAvailabilityTests(unittest.TestCase):
    def test_cmake_available(self):
        result = run([CMAKE, '--version'])
        self.assertEqual(result.returncode, 0, msg=result.stdout + result.stderr)


def main():
    if not SCRIPT.is_file() or not HELPER.is_file():
        print('missing partition helper or test target', file=sys.stderr)
        return 2
    suite = unittest.defaultTestLoader.loadTestsFromModule(sys.modules[__name__])
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == '__main__':
    sys.exit(main())
