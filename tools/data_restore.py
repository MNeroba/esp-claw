#!/usr/bin/env python3
"""Plan and prepare an offline DATA recovery tree from verified ESP-Claw backups."""
import argparse
import hashlib
import hmac
import json
import os
from pathlib import Path
import shutil
import stat
import sys
import zipfile

from data_backup import (
    MAX_MANIFEST, BackupError, archive_name, backup_scope, copy_and_hash,
    json_object, require, safe_path, validate_archive, validate_tree,
)

PLAN_SCHEMA = 'esp-claw-offline-restore-plan-v1'
DEFAULT_CLUSTER = 4096


def canonical_json(value):
    return json.dumps(value, ensure_ascii=False, sort_keys=True,
                      separators=(',', ':'), allow_nan=False).encode('utf-8')


def digest(value):
    return hashlib.sha256(canonical_json(value)).hexdigest()


def root_of(path):
    return '/' + path[1:].split('/', 1)[0]


def normalized_entries(entries):
    validate_tree(entries)
    result = {}
    for path, entry in entries.items():
        if entry['type'] == 'dir':
            result[path] = {'type': 'dir'}
        else:
            sha = entry.get('sha256')
            require(isinstance(sha, str) and len(sha) == 64 and
                    all(c in '0123456789abcdef' for c in sha), f'Invalid SHA-256: {path!r}')
            result[path] = {'type': 'file', 'size': entry['size'], 'sha256': sha}
    return result


def capacity_estimate(entries, usable_bytes, cluster_bytes):
    require(type(usable_bytes) is int and usable_bytes > 0, 'Specify positive usable FATFS bytes')
    require(type(cluster_bytes) is int and 512 <= cluster_bytes <= 65536 and
            cluster_bytes & (cluster_bytes - 1) == 0, 'Invalid allocation unit')
    file_bytes = validate_tree(entries)
    # Conservative estimate for a newly generated filesystem. Include rounded
    # file clusters, a short entry plus LFN entries for each child, dot entries
    # and end markers. Root may be a fixed FAT12/16 directory, so charging it
    # against data clusters can overestimate. Actual filesystem/image validation
    # is still required: this is not a proof of FATFS geometry or fit.
    def round_clusters(size):
        return ((size + cluster_bytes - 1) // cluster_bytes) * cluster_bytes

    directories = {'': 32}
    for path, entry in entries.items():
        if entry['type'] == 'dir':
            directories[path] = 96
    allocated = 0
    for path, entry in entries.items():
        parent, name = path.rsplit('/', 1)
        utf16_units = len(name.encode('utf-16-le')) // 2
        directories[parent] += 32 * (1 + (utf16_units + 13) // 13)
        if entry['type'] == 'file':
            allocated += round_clusters(entry['size'])
    allocated += sum(round_clusters(size) for size in directories.values())
    return {
        'usable_bytes': usable_bytes,
        'cluster_bytes': cluster_bytes,
        'file_bytes': file_bytes,
        'allocation_estimate_bytes': allocated,
        'estimated_headroom_bytes': usable_bytes - allocated,
        'fits_estimate': allocated <= usable_bytes,
    }


def build_plan(current, recovery, only, all_data, usable_bytes, cluster_bytes=DEFAULT_CLUSTER):
    require(current.get('scope') == 'all-data', 'Current backup must cover all DATA')
    require(bool(only) != bool(all_data), 'Select complete top-level roots or explicitly select all DATA')
    old = normalized_entries(current['entries'])
    incoming = normalized_entries(recovery['entries'])
    if all_data:
        require(recovery.get('scope') == 'all-data', 'Full replacement needs a full recovery backup')
        roots = None
        merged = incoming
    else:
        roots = backup_scope(only)
        require(roots and roots <= {root_of(path) for path in incoming},
                'Selected root is missing from the recovery backup')
        # Whole-root replacement avoids leaving a stale index beside a restored
        # journal. Outside the explicitly selected roots, preserve the current
        # backup exactly. The resulting tree is checked for cross-archive name
        # collisions and incomplete parent chains.
        merged = {path: entry for path, entry in old.items() if root_of(path) not in roots}
        merged.update({path: entry for path, entry in incoming.items() if root_of(path) in roots})
    validate_tree(merged)
    changes = {
        'add': sorted(merged.keys() - old.keys()),
        'remove': sorted(old.keys() - merged.keys()),
        'replace': sorted(path for path in merged.keys() & old.keys() if merged[path] != old[path]),
        'unchanged': sum(merged[path] == old[path] for path in merged.keys() & old.keys()),
    }
    plan = {
        'schema': PLAN_SCHEMA,
        'current_manifest_sha256': digest(current),
        'recovery_manifest_sha256': digest(recovery),
        'replace_roots': sorted(roots) if roots is not None else 'all-data',
        'capacity': capacity_estimate(merged, usable_bytes, cluster_bytes),
        'changes': changes,
        'entries': merged,
    }
    plan['plan_id'] = digest(plan)
    require(len(canonical_json(plan)) <= MAX_MANIFEST, 'Restore plan exceeds safety limit')
    return plan


def plan_restore(current_archive, recovery_archive, only, all_data, usable_bytes, cluster_bytes=DEFAULT_CLUSTER):
    with zipfile.ZipFile(current_archive) as current, zipfile.ZipFile(recovery_archive) as recovery:
        return build_plan(validate_archive(current), validate_archive(recovery), only,
                          all_data, usable_bytes, cluster_bytes)


def validate_plan(plan):
    require(plan.get('schema') == PLAN_SCHEMA, 'Unsupported restore plan')
    plan_id = plan.get('plan_id')
    require(isinstance(plan_id, str) and hmac.compare_digest(
        plan_id, digest({key: value for key, value in plan.items() if key != 'plan_id'})),
        'Restore plan digest mismatch')
    entries = normalized_entries(plan['entries'])
    require(entries == plan['entries'], 'Invalid restore plan entry metadata')
    capacity = plan['capacity']
    require(capacity == capacity_estimate(entries, capacity['usable_bytes'], capacity['cluster_bytes']) and
            capacity['fits_estimate'], 'Restore plan capacity check failed')
    return entries


def verify_tree(data_dir, entries):
    require(stat.S_ISDIR(data_dir.lstat().st_mode), 'Expected a real DATA directory')
    seen = set()
    pending = [(data_dir, '')]
    while pending:
        directory, prefix = pending.pop()
        with os.scandir(directory) as children:
            for child in children:
                path = prefix + '/' + child.name
                safe_path(path)
                require(path in entries and path not in seen, f'Unexpected restored entry: {path!r}')
                seen.add(path)
                entry = entries[path]
                info = child.stat(follow_symlinks=False)
                if entry['type'] == 'dir':
                    require(stat.S_ISDIR(info.st_mode), f'Invalid restored directory: {path!r}')
                    pending.append((Path(child.path), path))
                else:
                    require(stat.S_ISREG(info.st_mode) and info.st_size == entry['size'],
                            f'Invalid restored file: {path!r}')
                    fd = os.open(child.path, os.O_RDONLY | getattr(os, 'O_NOFOLLOW', 0))
                    with os.fdopen(fd, 'rb') as source:
                        require(copy_and_hash(source, entry['size']) == entry['sha256'],
                                f'Restored SHA-256 mismatch: {path!r}')
    require(seen == set(entries), 'Prepared DATA tree is incomplete')


def verify_prepared(output):
    output = Path(output)
    require(stat.S_ISDIR(output.lstat().st_mode), 'Expected a real recovery directory')
    require(set(p.name for p in output.iterdir()) == {'data', 'restore-plan.json'},
            'Unexpected files in recovery directory')
    plan_path = output / 'restore-plan.json'
    info = plan_path.lstat()
    require(stat.S_ISREG(info.st_mode) and info.st_size <= MAX_MANIFEST, 'Invalid restore plan file')
    fd = os.open(plan_path, os.O_RDONLY | getattr(os, 'O_NOFOLLOW', 0))
    with os.fdopen(fd, 'rb') as stream:
        raw = stream.read(MAX_MANIFEST + 1)
    require(len(raw) <= MAX_MANIFEST, 'Restore plan is too large')
    plan = json_object(raw)
    verify_tree(output / 'data', validate_plan(plan))
    return plan


def prepare_restore(current_archive, recovery_archive, output, only, all_data,
                    usable_bytes, cluster_bytes, plan_id):
    # Keep both archives open and revalidate their contents before any writes.
    with zipfile.ZipFile(current_archive) as current, zipfile.ZipFile(recovery_archive) as recovery:
        plan = build_plan(validate_archive(current), validate_archive(recovery), only,
                          all_data, usable_bytes, cluster_bytes)
        require(isinstance(plan_id, str) and hmac.compare_digest(plan_id, plan['plan_id']),
                'Plan changed or confirmation does not match; review plan again')
        entries = validate_plan(plan)
        roots = plan['replace_roots']
        output = Path(output)
        output.mkdir(mode=0o700)  # never overwrite an existing destination
        try:
            data_dir = output / 'data'
            data_dir.mkdir(mode=0o700)
            for path in sorted(entries, key=lambda p: (p.count('/'), p)):
                entry = entries[path]
                target = data_dir.joinpath(*path[1:].split('/'))
                if entry['type'] == 'dir':
                    target.mkdir(mode=0o700)
                else:
                    archive = recovery if roots == 'all-data' or root_of(path) in roots else current
                    fd = os.open(target, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
                    with os.fdopen(fd, 'wb') as sink, archive.open(archive_name(path)) as source:
                        require(copy_and_hash(source, entry['size'], sink) == entry['sha256'],
                                f'Archive changed during preparation: {path!r}')
            verify_tree(data_dir, entries)
            # This completion record is outside DATA and is written only after
            # verifying the materialized tree. Interrupted output has no valid
            # completion record; verify refuses it. No device or NVS writes.
            fd = os.open(output / 'restore-plan.json', os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
            with os.fdopen(fd, 'wb') as sink:
                sink.write(canonical_json(plan))
            return verify_prepared(output)
        except BaseException:
            shutil.rmtree(output)
            raise


def inventory(archive):
    """Read-only space accounting, not an attachment deletion list."""
    with zipfile.ZipFile(archive) as source:
        manifest = validate_archive(source)
    entries = normalized_entries(manifest['entries'])
    groups = {}
    inbox = {}
    for path, entry in entries.items():
        group = groups.setdefault(root_of(path), {'files': 0, 'directories': 0, 'bytes': 0})
        if entry['type'] == 'dir':
            group['directories'] += 1
        else:
            group['files'] += 1
            group['bytes'] += entry['size']
            if path.startswith('/inbox/'):
                parts = path.split('/')
                key = '/'.join(parts[:3]) if len(parts) > 3 else '/inbox'
                summary = inbox.setdefault(key, {'files': 0, 'bytes': 0})
                summary['files'] += 1
                summary['bytes'] += entry['size']
    return {'scope': manifest['scope'], 'total_file_bytes': validate_tree(entries),
            'groups': groups, 'inbox': inbox, 'deletion_candidates': [],
            'note': 'Paths and sizes do not prove attachment ownership or expiry. No deletion is authorized.'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='command', required=True)
    for name in ('plan', 'prepare'):
        p = commands.add_parser(name, help='Review a recovery plan' if name == 'plan' else 'Prepare a verified local recovery tree')
        p.add_argument('current', type=Path, help='Verified full current DATA backup')
        p.add_argument('recovery', type=Path, help='Verified recovery source backup')
        selection = p.add_mutually_exclusive_group(required=True)
        selection.add_argument('--only', action='append', metavar='/ROOT', help='Replace a whole top-level DATA entry')
        selection.add_argument('--all', action='store_true', dest='all_data', help='Replace all DATA explicitly')
        p.add_argument('--usable-bytes', required=True, type=int, help='Usable FATFS total_bytes from Status, not raw partition size')
        p.add_argument('--cluster-bytes', type=int, default=DEFAULT_CLUSTER, help='Actual allocation unit (default estimate: 4096)')
        if name == 'prepare':
            p.add_argument('output', type=Path, help='New local recovery directory')
            p.add_argument('--plan-id', required=True, help='Exact ID from the reviewed plan')
    p = commands.add_parser('verify', help='Recheck the prepared tree and plan')
    p.add_argument('output', type=Path)
    p = commands.add_parser('inventory', help='Read-only storage group and inbox size report from a verified archive')
    p.add_argument('archive', type=Path)
    args = parser.parse_args()
    try:
        if args.command == 'plan':
            result = plan_restore(args.current, args.recovery, args.only, args.all_data,
                                  args.usable_bytes, args.cluster_bytes)
        elif args.command == 'prepare':
            result = prepare_restore(args.current, args.recovery, args.output, args.only, args.all_data,
                                     args.usable_bytes, args.cluster_bytes, args.plan_id)
        elif args.command == 'verify':
            result = verify_prepared(args.output)
        else:
            result = inventory(args.archive)
        print(json.dumps(result, ensure_ascii=False, sort_keys=True, indent=2))
    except (OSError, ValueError, KeyError, TypeError, RuntimeError, zipfile.BadZipFile, BackupError) as err:
        print(f'Recovery operation failed: {err}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
