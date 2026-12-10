#!/usr/bin/env python3
"""Keep edge_agent partition selection in sync with the selected board.

The generated ``components/gen_bmgr_codes/board_manager.defaults`` is the
single source of truth for the board flash size (and, optionally, the
partition-table offset).  This helper has two jobs:

``migrate``
    Update only the partition-selection keys in an existing ``sdkconfig``.
    Every other line, comment and line ending is preserved byte-for-byte.
    The operation is idempotent and the file is replaced atomically.

``verify``
    Check the *effective* sdkconfig (after ESP-IDF Kconfig has run) and,
    when supplied, the generated partition-table binary.  A mismatch is a
    hard error so stale 8 MB settings cannot silently survive a configure or
    a build for a 16 MB board.

Only the Python standard library is used; the script runs with the Python
interpreter that ESP-IDF already requires.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import stat
import struct
import sys
from pathlib import Path

SUPPORTED_FLASH_SIZES = (4, 8, 16, 32)
PARTITION_CHOICE_SYMBOLS = (
    'CONFIG_PARTITION_TABLE_SINGLE_APP',
    'CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE',
    'CONFIG_PARTITION_TABLE_SINGLE_APP_ENCRYPTED_NVS',
    'CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE_ENC_NVS',
    'CONFIG_PARTITION_TABLE_TWO_OTA',
    'CONFIG_PARTITION_TABLE_TWO_OTA_LARGE',
    'CONFIG_PARTITION_TABLE_TWO_OTA_ENCRYPTED_NVS',
    'CONFIG_PARTITION_TABLE_SINGLE_APP_TEE',
    'CONFIG_PARTITION_TABLE_TWO_OTA_TEE',
)
CUSTOM_PARTITION_SYMBOL = 'CONFIG_PARTITION_TABLE_CUSTOM'
FLASH_SIZE_SYMBOL_RE = re.compile(r'^CONFIG_ESPTOOLPY_FLASHSIZE_(\d+)MB$')
MARKER = '# --- edge_agent partition selection (managed automatically) ---'

SETTING_RE = re.compile(r'^\s*CONFIG_([A-Za-z0-9_]+)\s*=\s*(.*?)\s*$')
UNSET_RE = re.compile(r'^\s*#\s*CONFIG_([A-Za-z0-9_]+)\s+is\s+not\s+set\s*$')

APP_TYPE = 0x00
DATA_TYPE = 0x01
BOOTLOADER_TYPE = 0x02
PARTITION_TABLE_TYPE = 0x03

TYPE_VALUES = {
    'app': APP_TYPE,
    'data': DATA_TYPE,
    'bootloader': BOOTLOADER_TYPE,
    'partition_table': PARTITION_TABLE_TYPE,
}
DATA_SUBTYPES = {
    'ota': 0x00,
    'phy': 0x01,
    'nvs': 0x02,
    'coredump': 0x03,
    'nvs_keys': 0x04,
    'efuse': 0x05,
    'undefined': 0x06,
    'esphttpd': 0x80,
    'fat': 0x81,
    'spiffs': 0x82,
    'littlefs': 0x83,
    'tee_ota': 0x90,
}
APP_SUBTYPES = {
    'factory': 0x00,
    'test': 0x20,
}
ALIGNMENT = {
    APP_TYPE: 0x10000,
    DATA_TYPE: 0x1000,
    BOOTLOADER_TYPE: 0x1000,
    PARTITION_TABLE_TYPE: 0x1000,
}
PARTITION_FLAGS = {'encrypted': 1 << 0, 'readonly': 1 << 1}
PARTITION_MAGIC = b'\xaa\x50'
MD5_MAGIC = b'\xeb\xeb'
PARTITION_ENTRY_SIZE = 32
PARTITION_TABLE_SECTOR = 0x1000
MAX_PARTITION_NAME = 16


class PartitionDefaultsError(Exception):
    """A malformed or inconsistent partition-selection input."""


def _split_lines(text):
    """Return ``[(body, eol)]`` preserving every original line ending."""
    lines = text.splitlines(keepends=True)
    if ''.join(lines) != text:
        raise PartitionDefaultsError('unsupported line separators in sdkconfig')
    result = []
    for line in lines:
        if line.endswith('\r\n'):
            result.append((line[:-2], '\r\n'))
        elif line.endswith('\n'):
            result.append((line[:-1], '\n'))
        elif line.endswith('\r'):
            result.append((line[:-1], '\r'))
        else:
            result.append((line, ''))
    return result


def _detect_eol(lines):
    for _, eol in lines:
        if eol:
            return eol
    return '\n'


def _read_text(path):
    data = path.read_bytes()
    try:
        return data.decode('utf-8')
    except UnicodeDecodeError:
        # Keep arbitrary bytes intact; sdkconfig values are ASCII in practice.
        return data.decode('utf-8', 'surrogateescape')


def _write_text_atomic(path, text):
    data = text.encode('utf-8', 'surrogateescape')
    mode = None
    try:
        mode = stat.S_IMODE(path.stat().st_mode)
    except OSError:
        pass
    tmp = path.with_name(path.name + '.edge_agent_tmp')
    try:
        with open(tmp, 'wb') as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        if mode is not None:
            os.chmod(tmp, mode)
        os.replace(tmp, path)
    finally:
        try:
            if tmp.exists():
                tmp.unlink()
        except OSError:
            pass


def _unquote(value):
    value = value.strip()
    if len(value) >= 2 and value[0] == value[-1] and value[0] in '"\'':
        return value[1:-1]
    return value


def _parse_int(value, what):
    try:
        return int(value, 0)
    except (TypeError, ValueError):
        raise PartitionDefaultsError('invalid %s: %r' % (what, value))


def _parse_size(value):
    match = re.fullmatch(r'\s*(0x[0-9a-fA-F]+|\d+)\s*([KkMm]?)\s*', value)
    if not match:
        raise PartitionDefaultsError('invalid partition size: %r' % value)
    size = int(match.group(1), 0)
    suffix = match.group(2).lower()
    if suffix == 'k':
        size *= 1024
    elif suffix == 'm':
        size *= 1024 * 1024
    if size <= 0:
        raise PartitionDefaultsError('partition size must be positive: %r' % value)
    return size


def _parse_type(value):
    if value in TYPE_VALUES:
        return TYPE_VALUES[value]
    parsed = _parse_int(value, 'partition type')
    if parsed not in (APP_TYPE, DATA_TYPE, BOOTLOADER_TYPE, PARTITION_TABLE_TYPE):
        raise PartitionDefaultsError('unsupported partition type: %r' % value)
    return parsed


def _parse_subtype(partition_type, value):
    table = {
        APP_TYPE: APP_SUBTYPES,
        DATA_TYPE: DATA_SUBTYPES,
    }.get(partition_type, {})
    if value in table:
        return table[value]
    ota_match = re.fullmatch(r'ota_(\d+)', value)
    if partition_type == APP_TYPE and ota_match:
        slot = int(ota_match.group(1))
        if 0 <= slot < 16:
            return 0x10 + slot
    if partition_type == APP_TYPE and value == 'factory':
        return 0x00
    return _parse_int(value, 'partition subtype')


def _parse_flags(value):
    flags = 0
    for item in (part.strip() for part in value.split(',')):
        if not item:
            continue
        if item not in PARTITION_FLAGS:
            raise PartitionDefaultsError('unsupported partition flag: %r' % item)
        flags |= PARTITION_FLAGS[item]
    return flags


class CsvEntry:
    def __init__(self, name, partition_type, subtype, offset, size, flags):
        self.name = name
        self.type = partition_type
        self.subtype = subtype
        self.offset = offset
        self.size = size
        self.flags = flags


def parse_partition_csv(path):
    entries = []
    for line_number, raw in enumerate(_read_text(path).splitlines(), start=1):
        line = raw.strip()
        if not line or line.startswith('#'):
            continue
        fields = [field.strip() for field in line.split(',')]
        if len(fields) < 5:
            raise PartitionDefaultsError(
                '%s:%d: expected at least Name,Type,SubType,Offset,Size' % (path, line_number))
        name, type_text, subtype_text, offset_text, size_text = fields[:5]
        flags_text = fields[5] if len(fields) > 5 else ''
        if not name:
            raise PartitionDefaultsError('%s:%d: empty partition name' % (path, line_number))
        if len(name.encode('utf-8')) > MAX_PARTITION_NAME:
            raise PartitionDefaultsError(
                '%s:%d: partition name longer than %d bytes: %r'
                % (path, line_number, MAX_PARTITION_NAME, name))
        partition_type = _parse_type(type_text)
        subtype = _parse_subtype(partition_type, subtype_text)
        offset = _parse_int(offset_text, 'partition offset') if offset_text else None
        size = _parse_size(size_text)
        entries.append(CsvEntry(name, partition_type, subtype, offset, size,
                                _parse_flags(flags_text)))
    if not entries:
        raise PartitionDefaultsError('%s: no partition entries found' % path)
    return entries


def _align_up(value, alignment):
    return (value + alignment - 1) // alignment * alignment


def expected_layout(entries, table_offset):
    """Resolve blank CSV offsets and validate alignment/overlap bounds."""
    cursor = table_offset + PARTITION_TABLE_SECTOR
    layout = []
    for entry in entries:
        alignment = ALIGNMENT.get(entry.type, PARTITION_TABLE_SECTOR)
        offset = entry.offset
        if offset is None:
            offset = _align_up(cursor, alignment)
        elif offset % alignment:
            raise PartitionDefaultsError(
                'partition %r offset 0x%X is not aligned to 0x%X'
                % (entry.name, offset, alignment))
        if offset < table_offset + PARTITION_TABLE_SECTOR:
            raise PartitionDefaultsError(
                'partition %r offset 0x%X overlaps the partition table at 0x%X'
                % (entry.name, offset, table_offset))
        if layout and offset < layout[-1][1] + layout[-1][0].size:
            raise PartitionDefaultsError(
                'partition %r offset 0x%X overlaps previous partition %r'
                % (entry.name, offset, layout[-1][0].name))
        layout.append((entry, offset))
        cursor = offset + entry.size
    return layout


def _parse_sdkconfig_values(text):
    values = {}
    for body, _ in _split_lines(text):
        match = SETTING_RE.match(body)
        if match:
            values['CONFIG_' + match.group(1)] = match.group(2)
            continue
        match = UNSET_RE.match(body)
        if match:
            values['CONFIG_' + match.group(1)] = 'n'
    return values


def _managed_name(body):
    match = SETTING_RE.match(body)
    if match:
        return 'CONFIG_' + match.group(1)
    match = UNSET_RE.match(body)
    if match:
        return 'CONFIG_' + match.group(1)
    return None


def _desired_lines(flash_size, partition_filename, partition_offset):
    desired = [
        ('CONFIG_ESPTOOLPY_FLASHSIZE', 'CONFIG_ESPTOOLPY_FLASHSIZE="%dMB"' % flash_size),
        ('CONFIG_ESPTOOLPY_FLASHSIZE_%dMB' % flash_size,
         'CONFIG_ESPTOOLPY_FLASHSIZE_%dMB=y' % flash_size),
        (CUSTOM_PARTITION_SYMBOL, '%s=y' % CUSTOM_PARTITION_SYMBOL),
        ('CONFIG_PARTITION_TABLE_CUSTOM_FILENAME',
         'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="%s"' % partition_filename),
        ('CONFIG_PARTITION_TABLE_FILENAME',
         'CONFIG_PARTITION_TABLE_FILENAME="%s"' % partition_filename),
    ]
    if partition_offset:
        desired.append(('CONFIG_PARTITION_TABLE_OFFSET',
                        'CONFIG_PARTITION_TABLE_OFFSET=%s' % partition_offset))
    return desired


def migrate_text(text, flash_size, partition_filename, partition_offset):
    """Return ``(new_text, changes)``; only managed lines can change."""
    lines = _split_lines(text)
    if lines:
        eol = _detect_eol(lines)
    else:
        eol = '\n'
    desired = _desired_lines(flash_size, partition_filename, partition_offset)
    desired_by_name = dict(desired)
    handled = set()
    changes = []
    output = []

    for body, line_eol in lines:
        name = _managed_name(body)
        if name is None:
            output.append((body, line_eol))
            continue

        is_flash_choice = FLASH_SIZE_SYMBOL_RE.match(name) is not None
        is_partition_choice = name in PARTITION_CHOICE_SYMBOLS
        if not (is_flash_choice or is_partition_choice or name in desired_by_name):
            output.append((body, line_eol))
            continue

        if name in handled:
            changes.append((name, body.strip(), '<removed duplicate>'))
            continue

        if is_flash_choice:
            size = int(FLASH_SIZE_SYMBOL_RE.match(name).group(1))
            new_body = desired_by_name.get(name)
            if new_body is None:
                new_body = '# %s is not set' % name
        elif is_partition_choice:
            new_body = desired_by_name.get(name)
            if new_body is None:
                new_body = '# %s is not set' % name
        else:
            new_body = desired_by_name[name]

        handled.add(name)
        if body != new_body:
            changes.append((name, body.strip(), new_body))
        output.append((new_body, line_eol))

    missing = [(name, line) for name, line in desired if name not in handled]
    appended = bool(missing)
    if appended:
        if output and output[-1][1] == '':
            output[-1] = (output[-1][0], eol)
        if MARKER not in text:
            output.append((MARKER, eol))
        for name, line in missing:
            changes.append((name, '<missing>', line))
            output.append((line, eol))

    new_text = ''.join(body + line_eol for body, line_eol in output)
    return new_text, changes


def _verify_config(values, flash_size, partition_filename, partition_offset):
    issues = []

    def check_equal(symbol, expected, description):
        actual = values.get(symbol)
        if actual is None:
            issues.append('missing %s (%s)' % (symbol, description))
            return
        if _unquote(actual) != expected:
            issues.append('%s is %r, expected %r (%s)'
                          % (symbol, _unquote(actual), expected, description))

    selected = []
    for name, value in values.items():
        match = FLASH_SIZE_SYMBOL_RE.match(name)
        if match and _unquote(value) == 'y':
            selected.append(int(match.group(1)))
    selected.sort()
    expected_selected = [flash_size]
    if selected != expected_selected:
        issues.append(
            'effective flash size selection is %s, expected %dMB '
            '(exactly one CONFIG_ESPTOOLPY_FLASHSIZE_<N>MB must be y)'
            % (selected, flash_size))
    if 'CONFIG_ESPTOOLPY_FLASHSIZE' in values:
        actual_size = _unquote(values['CONFIG_ESPTOOLPY_FLASHSIZE'])
        if actual_size != '%dMB' % flash_size:
            issues.append('CONFIG_ESPTOOLPY_FLASHSIZE is %r, expected %r'
                          % (actual_size, '%dMB' % flash_size))

    check_equal(CUSTOM_PARTITION_SYMBOL, 'y', 'custom partition table must be selected')
    check_equal('CONFIG_PARTITION_TABLE_CUSTOM_FILENAME', partition_filename,
                'custom partition filename')

    table_filename = values.get('CONFIG_PARTITION_TABLE_FILENAME')
    if table_filename is not None and _unquote(table_filename) != partition_filename:
        issues.append('CONFIG_PARTITION_TABLE_FILENAME is %r, expected %r'
                      % (_unquote(table_filename), partition_filename))

    selected_choices = [name for name in PARTITION_CHOICE_SYMBOLS
                        if _unquote(values.get(name, 'n')) == 'y']
    unexpected_choices = [name for name in selected_choices if name != CUSTOM_PARTITION_SYMBOL]
    if unexpected_choices:
        issues.append('conflicting partition table choice(s) selected: %s'
                      % ', '.join(unexpected_choices))

    if partition_offset:
        expected_offset = _parse_int(partition_offset, 'expected partition offset')
        actual_offset = values.get('CONFIG_PARTITION_TABLE_OFFSET')
        if actual_offset is None:
            issues.append('missing CONFIG_PARTITION_TABLE_OFFSET, expected %s'
                          % partition_offset)
        elif _parse_int(actual_offset, 'effective partition offset') != expected_offset:
            issues.append('CONFIG_PARTITION_TABLE_OFFSET is %s, expected %s (%s)'
                          % (actual_offset, partition_offset,
                             '0x%X' % expected_offset))
    return issues


def _parse_partition_binary(path):
    data = path.read_bytes()
    entries = []
    md5 = hashlib.md5()
    offset = 0
    while offset < len(data):
        block = data[offset:offset + PARTITION_ENTRY_SIZE]
        if len(block) != PARTITION_ENTRY_SIZE:
            raise PartitionDefaultsError(
                '%s: partition table length is not a multiple of %d bytes'
                % (path, PARTITION_ENTRY_SIZE))
        if block == b'\xff' * PARTITION_ENTRY_SIZE:
            return entries
        if block[:2] == MD5_MAGIC:
            if block[16:] != md5.digest():
                raise PartitionDefaultsError('%s: partition table MD5 checksum mismatch' % path)
            offset += PARTITION_ENTRY_SIZE
            continue
        if block[:2] != PARTITION_MAGIC:
            raise PartitionDefaultsError(
                '%s: invalid partition magic at offset 0x%X' % (path, offset))
        _, partition_type, subtype, entry_offset, size, name, flags = struct.unpack(
            '<2sBBLL16sL', block)
        name = name.split(b'\x00', 1)[0].decode('utf-8', 'replace')
        entries.append(CsvEntry(name, partition_type, subtype, entry_offset, size, flags))
        md5.update(block)
        offset += PARTITION_ENTRY_SIZE
    if not entries:
        raise PartitionDefaultsError('%s: no partition entries found' % path)
    return entries


def _compare_binary_to_layout(binary_entries, layout, partition_bin):
    issues = []
    if len(binary_entries) != len(layout):
        issues.append('%s has %d partition entries, expected %d from the CSV'
                      % (partition_bin, len(binary_entries), len(layout)))
    for index, (binary, (csv_entry, expected_offset)) in enumerate(zip(binary_entries, layout)):
        prefix = 'partition %d (%r)' % (index, csv_entry.name)
        if binary.name != csv_entry.name:
            issues.append('%s: binary name is %r, expected %r'
                          % (prefix, binary.name, csv_entry.name))
        if binary.type != csv_entry.type:
            issues.append('%s: binary type is 0x%X, expected 0x%X'
                          % (prefix, binary.type, csv_entry.type))
        if binary.subtype != csv_entry.subtype:
            issues.append('%s: binary subtype is 0x%X, expected 0x%X'
                          % (prefix, binary.subtype, csv_entry.subtype))
        if binary.offset != expected_offset:
            issues.append('%s: binary offset is 0x%X, expected 0x%X'
                          % (prefix, binary.offset, expected_offset))
        if binary.size != csv_entry.size:
            issues.append('%s: binary size is 0x%X, expected 0x%X'
                          % (prefix, binary.size, csv_entry.size))
        if binary.flags != csv_entry.flags:
            issues.append('%s: binary flags are 0x%X, expected 0x%X'
                          % (prefix, binary.flags, csv_entry.flags))
    return issues


def _verify_csv_and_binary(csv_path, partition_bin, flash_size, table_offset):
    issues = []
    if not csv_path.is_file():
        return ['partition CSV not found: %s' % csv_path]
    try:
        entries = parse_partition_csv(csv_path)
        layout = expected_layout(entries, table_offset)
    except PartitionDefaultsError as error:
        return [str(error)]

    flash_bytes = flash_size * 1024 * 1024
    for entry, entry_offset in layout:
        if entry_offset + entry.size > flash_bytes:
            issues.append(
                'partition %r ends at 0x%X, beyond the %dMB flash limit 0x%X'
                % (entry.name, entry_offset + entry.size, flash_size, flash_bytes))
    if layout and layout[0][1] < table_offset + PARTITION_TABLE_SECTOR:
        issues.append('partition table at 0x%X overlaps the first partition at 0x%X'
                      % (table_offset, layout[0][1]))

    if partition_bin is not None:
        if not partition_bin.is_file():
            issues.append('partition binary not found: %s' % partition_bin)
        else:
            try:
                binary_entries = _parse_partition_binary(partition_bin)
                issues.extend(_compare_binary_to_layout(binary_entries, layout, partition_bin))
            except PartitionDefaultsError as error:
                issues.append(str(error))
    return issues


def migrate_command(args):
    sdkconfig = Path(args.sdkconfig)
    if not sdkconfig.is_file():
        raise PartitionDefaultsError('sdkconfig not found: %s' % sdkconfig)
    text = _read_text(sdkconfig)
    bom = '\ufeff' if text.startswith('\ufeff') else ''
    body = text[len(bom):]
    new_body, changes = migrate_text(body, args.flash_size_mb,
                                     args.partition_filename, args.partition_offset)
    if not changes:
        print('partition selection already consistent: %s' % sdkconfig)
        return 0
    if args.dry_run:
        print('would update %d managed setting(s) in %s:' % (len(changes), sdkconfig))
    else:
        _write_text_atomic(sdkconfig, bom + new_body)
        print('updated %d managed setting(s) in %s:' % (len(changes), sdkconfig))
    for name, old, new in changes:
        print('  %s: %s -> %s' % (name, old, new))
    return 0


def verify_command(args):
    sdkconfig = Path(args.sdkconfig)
    if not sdkconfig.is_file():
        raise PartitionDefaultsError('effective sdkconfig not found: %s' % sdkconfig)
    values = _parse_sdkconfig_values(_read_text(sdkconfig))
    issues = _verify_config(values, args.flash_size_mb,
                            args.partition_filename, args.partition_offset)

    table_offset = args.partition_offset
    if not table_offset:
        table_offset = values.get('CONFIG_PARTITION_TABLE_OFFSET')
        if table_offset:
            table_offset = '0x%X' % _parse_int(table_offset, 'effective partition offset')
        else:
            table_offset = '0x8000'
    table_offset_value = _parse_int(table_offset, 'partition table offset')

    if args.partition_csv:
        issues.extend(_verify_csv_and_binary(Path(args.partition_csv),
                                             Path(args.partition_bin) if args.partition_bin else None,
                                             args.flash_size_mb, table_offset_value))
    elif args.partition_bin:
        issues.append('--partition-bin requires --partition-csv')

    if issues:
        for issue in issues:
            print(' - %s' % issue, file=sys.stderr)
        print('error: effective partition configuration does not match board flash size %dMB '
              'and partition file %s' % (args.flash_size_mb, args.partition_filename),
              file=sys.stderr)
        return 1

    message = ('Partition configuration OK: %dMB flash, %s, table offset 0x%X'
               % (args.flash_size_mb, args.partition_filename, table_offset_value))
    if args.partition_csv:
        entries = parse_partition_csv(Path(args.partition_csv))
        layout = expected_layout(entries, table_offset_value)
        message += ', %d entries, last end 0x%X' % (
            len(layout), layout[-1][1] + layout[-1][0].size)
    if args.partition_bin:
        message += ', binary verified'
    print(message)
    return 0


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    subparsers = parser.add_subparsers(dest='command', required=True)

    migrate = subparsers.add_parser('migrate', help='update managed keys in an existing sdkconfig')
    migrate.add_argument('--sdkconfig', required=True)
    migrate.add_argument('--flash-size-mb', type=int, choices=SUPPORTED_FLASH_SIZES, required=True)
    migrate.add_argument('--partition-filename', required=True)
    migrate.add_argument('--partition-offset')
    migrate.add_argument('--dry-run', action='store_true')
    migrate.set_defaults(func=migrate_command)

    verify = subparsers.add_parser('verify', help='verify effective sdkconfig and partition binary')
    verify.add_argument('--sdkconfig', required=True)
    verify.add_argument('--flash-size-mb', type=int, choices=SUPPORTED_FLASH_SIZES, required=True)
    verify.add_argument('--partition-filename', required=True)
    verify.add_argument('--partition-offset')
    verify.add_argument('--partition-csv')
    verify.add_argument('--partition-bin')
    verify.set_defaults(func=verify_command)
    return parser


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except PartitionDefaultsError as error:
        print('error: %s' % error, file=sys.stderr)
        return 2
    except OSError as error:
        print('error: %s' % error, file=sys.stderr)
        return 2


if __name__ == '__main__':
    sys.exit(main())
