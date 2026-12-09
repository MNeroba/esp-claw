#!/usr/bin/env python3
"""Read-only ESP-Claw DATA backup, verification and offline selective recovery."""
import argparse
import datetime as dt
import getpass
import hashlib
import hmac
import http.cookiejar
import json
import os
from pathlib import Path
import shutil
import stat
import sys
import unicodedata
import urllib.error
import urllib.parse
import urllib.request
import zipfile

SCHEMA = 'esp-claw-data-backup-v1'
MAX_ENTRIES = 8192
MAX_BYTES = 16 * 1024 * 1024
MAX_MANIFEST = 4 * 1024 * 1024
PAGE = 64
CHUNK = 64 * 1024
TIMEOUT = 30


class BackupError(Exception):
    pass


def require(condition, message):
    if not condition:
        raise BackupError(message)


def count(value):
    return type(value) is int and value >= 0


def safe_path(path):
    """Strict subset of FATFS paths, also safe on Windows/macOS/Linux."""
    require(isinstance(path, str) and path.startswith('/') and path != '/',
            'Invalid relative DATA path')
    require('..' not in path and '\ufffd' not in path, f'Unsafe path: {path!r}')
    parts = path[1:].split('/')
    require(len(parts) <= 32, f'Path is too deep: {path!r}')
    for part in parts:
        require(part and part != '.' and not part.endswith(('.', ' ')) and
                not any(c in '<>:"\\|?*' or ord(c) < 32 or ord(c) == 127 for c in part),
                f'Unsafe path component: {path!r}')
        stem = part.split('.')[0].upper()
        require(stem not in {'CON', 'PRN', 'AUX', 'NUL', 'CONIN$', 'CONOUT$'} and
                not (len(stem) == 4 and stem[:3] in ('COM', 'LPT') and
                     stem[3] in '123456789¹²³'), f'Nonportable path: {path!r}')
    encoded = urllib.parse.quote(path, safe='/')
    # The firmware's URI path buffer is 256 bytes before percent-decoding.
    require(len(encoded) < 256 and len(urllib.parse.quote(path, safe='')) < 256,
            f'Path exceeds the current device API limit: {path!r}')
    return path


def canonical(path):
    return unicodedata.normalize('NFC', path).casefold()


def validate_tree(entries):
    require(isinstance(entries, dict) and len(entries) <= MAX_ENTRIES, 'Too many DATA entries')
    seen = set()
    total = 0
    for path, entry in entries.items():
        safe_path(path)
        key = canonical(path)
        require(key not in seen, f'Case/Unicode collision: {path!r}')
        seen.add(key)
        require(isinstance(entry, dict) and entry.get('type') in ('dir', 'file'), 'Invalid entry')
        parent = path.rsplit('/', 1)[0]
        if parent:
            parent_entry = entries.get(parent)
            require(isinstance(parent_entry, dict) and parent_entry.get('type') == 'dir',
                    f'Missing parent: {path!r}')
        if entry['type'] == 'file':
            size = entry.get('size')
            require(count(size), f'Invalid size: {path!r}')
            total += size
            require(total <= MAX_BYTES, 'DATA exceeds the backup safety limit')
    return total


def json_object(raw):
    def unique(pairs):
        obj = {}
        for key, value in pairs:
            require(key not in obj, 'Duplicate JSON key')
            obj[key] = value
        return obj
    def invalid_constant(value):
        raise BackupError(f'Invalid JSON constant: {value}')
    value = json.loads(raw, object_pairs_hook=unique, parse_constant=invalid_constant)
    require(isinstance(value, dict), 'Expected a JSON object')
    return value


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        raise BackupError('Device redirects are not allowed')


class Device:
    def __init__(self, url):
        parsed = urllib.parse.urlsplit(url)
        require(parsed.scheme in ('http', 'https') and parsed.hostname and
                not parsed.username and not parsed.password and parsed.path in ('', '/') and
                not parsed.query and not parsed.fragment, 'Use the device origin, e.g. http://esp-claw.local')
        self.origin = f'{parsed.scheme}://{parsed.netloc}'
        self.opener = urllib.request.build_opener(
            urllib.request.ProxyHandler({}), NoRedirect(),
            urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))
        self.logged_in = False

    def request(self, path, body=None):
        require(path.startswith('/') and not path.startswith('//'), 'Invalid device request')
        headers = {'Cache-Control': 'no-store', 'Accept-Encoding': 'identity'}
        if body is not None:
            headers.update({'Origin': self.origin, 'Content-Type': 'application/json'})
            body = json.dumps(body).encode('utf-8')
        return self.opener.open(urllib.request.Request(self.origin + path, data=body, headers=headers),
                                timeout=TIMEOUT)

    def json(self, path, body=None):
        with self.request(path, body) as response:
            raw = response.read(MAX_MANIFEST + 1)
        require(len(raw) <= MAX_MANIFEST, 'Device JSON exceeds safety limit')
        return json_object(raw)

    def login(self, password):
        auth = self.json('/api/auth/status')
        require(auth.get('configured') is True, 'Configure the Web administrator first')
        challenge = self.json('/api/auth/challenge')
        nonce = bytes.fromhex(challenge['challenge'])
        salt = bytes.fromhex(challenge['salt'])
        iterations = challenge['iterations']
        require(len(nonce) == 32 and len(salt) == 16 and count(iterations) and
                1 <= iterations <= 1_000_000, 'Invalid login challenge')
        verifier = hashlib.pbkdf2_hmac('sha256', password.encode('utf-8'), salt, iterations, 32)
        proof = hmac.new(verifier, nonce, hashlib.sha256).hexdigest()
        reply = self.json('/api/auth/login', {'challenge': challenge['challenge'], 'proof': proof})
        require(reply.get('ok') is True, 'Administrator login failed')
        self.logged_in = True

    def logout(self):
        if self.logged_in:
            try:
                self.json('/api/auth/logout', {})
            except (OSError, ValueError, KeyError, BackupError):
                pass
            self.logged_in = False

    def idle_snapshot(self):
        status = self.json('/api/status')
        agent = status.get('agent') or {}
        boot = status.get('boot_id')
        require(isinstance(boot, str) and bool(boot) and
                (status.get('snapshot') or {}).get('stale') is False and
                agent.get('phase') == 'idle' and agent.get('queue_size') == 0 and
                count(agent.get('messages_processed')) and
                (status.get('storage') or {}).get('filesystem', {}).get('mounted') is True and
                (status.get('llm') or {}).get('last_request_status') != 'running',
                'Device is busy, storage is unavailable or status is stale; pause tasks and try again')
        return (boot, agent['messages_processed'], agent.get('tool_calls'))

    def tree(self, scope=None):
        # A scoped backup still validates the root listing but never traverses
        # unselected subtrees. It cannot be mistaken for a full DATA backup.
        scope = backup_scope(scope)
        entries = {}
        todo = ['/']
        root_seen = set()
        while todo:
            directory = todo.pop()
            offset = 0
            total = None
            while True:
                query = urllib.parse.urlencode({'path': directory, 'offset': offset, 'limit': PAGE})
                page = self.json('/api/files?' + query)
                require(page.get('path') == directory and page.get('offset') == offset and
                        page.get('invalid_count') == 0 and page.get('inaccessible_count') == 0,
                        f'Directory is unreadable, incomplete or contains damaged entries: {directory!r}')
                n = page.get('total')
                items = page.get('entries')
                require(count(n) and n <= MAX_ENTRIES and (total is None or total == n) and
                        isinstance(items, list) and len(items) <= PAGE and offset + len(items) <= n,
                        f'Invalid or changing directory pagination: {directory!r}')
                total = n
                for item in items:
                    require(isinstance(item, dict) and isinstance(item.get('name'), str) and
                            item.get('accessible') is True and item.get('invalid_name') is False and
                            type(item.get('is_dir')) is bool, 'Invalid directory entry')
                    name = item['name']
                    path = directory.rstrip('/') + '/' + name
                    require('/' not in name and item.get('path') == path and path not in entries,
                            f'Duplicate or unexpected DATA path: {path!r}')
                    safe_path(path)
                    if directory == '/':
                        require(path not in root_seen, 'Duplicate root entry')
                        root_seen.add(path)
                        require(len(root_seen) <= MAX_ENTRIES, 'Too many root entries')
                        if scope is not None and path not in scope:
                            continue
                    entry = {'type': 'dir'} if item['is_dir'] else {'type': 'file', 'size': item.get('size')}
                    entries[path] = entry
                    require(len(entries) <= MAX_ENTRIES, 'Too many DATA entries')
                    if item['is_dir']:
                        todo.append(path)
                offset += len(items)
                more = offset < total
                require(page.get('has_more') is more and (not more or bool(items)),
                        f'Incomplete directory page: {directory!r}')
                if not more:
                    break
        require(scope is None or scope <= root_seen, 'Selected DATA path does not exist')
        validate_tree(entries)
        return entries

    def file(self, path):
        return self.request('/files' + urllib.parse.quote(safe_path(path), safe='/'))


def copy_and_hash(source, expected, target=None):
    digest = hashlib.sha256()
    size = 0
    while True:
        block = source.read(CHUNK)
        if not block:
            break
        size += len(block)
        require(size <= expected, 'File grew or exceeds its manifest size')
        digest.update(block)
        if target is not None:
            target.write(block)
    require(size == expected, 'File was truncated or changed size')
    return digest.hexdigest()


def archive_name(path):
    return 'data' + path


def backup_scope(prefixes):
    if not prefixes:
        return None
    require(isinstance(prefixes, (list, tuple, set)), 'Invalid backup scope')
    result = set()
    for prefix in prefixes:
        safe_path(prefix)
        require(prefix.count('/') == 1, 'Backup --only selects complete top-level DATA entries')
        result.add(prefix)
    return result


def backup(device, output, prefixes=None):
    scope = backup_scope(prefixes)
    snapshot = device.idle_snapshot()
    tree = device.tree(scope)
    # Exclusive publication: never replace an existing backup; a crash before
    # the final manifest/central directory leaves an archive that verify rejects.
    fd = os.open(output, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
    try:
        with os.fdopen(fd, 'wb') as stream, zipfile.ZipFile(stream, 'w', zipfile.ZIP_DEFLATED) as z:
            manifest_entries = {}
            for path, item in sorted(tree.items()):
                record = dict(item)
                if item['type'] == 'file':
                    with device.file(path) as source, z.open(archive_name(path), 'w') as target:
                        record['sha256'] = copy_and_hash(source, item['size'], target)
                manifest_entries[path] = record
            require(device.idle_snapshot() == snapshot and device.tree(scope) == tree,
                    'DATA or agent state changed during backup')
            for path, record in manifest_entries.items():
                if record['type'] == 'file':
                    with device.file(path) as source:
                        require(copy_and_hash(source, record['size']) == record['sha256'],
                                f'DATA changed during backup: {path!r}')
            require(device.tree(scope) == tree and device.idle_snapshot() == snapshot,
                    'DATA or agent state changed during verification')
            manifest = {'schema': SCHEMA, 'created_at': dt.datetime.now(dt.timezone.utc).isoformat(),
                        'consistency': 'live-double-read', 'source_boot_id': snapshot[0],
                        'scope': sorted(scope) if scope is not None else 'all-data',
                        'entries': manifest_entries}
            raw = json.dumps(manifest, ensure_ascii=False, sort_keys=True).encode('utf-8')
            require(len(raw) <= MAX_MANIFEST, 'Manifest exceeds safety limit')
            z.writestr('manifest.json', raw)
        return verify(output)
    except BaseException:
        Path(output).unlink(missing_ok=True)
        raise


def read_manifest(z):
    infos = z.infolist()
    require(len(infos) <= MAX_ENTRIES + 1, 'Too many ZIP members')
    members = {}
    for info in infos:
        mode = info.external_attr >> 16
        require(info.filename == info.orig_filename and info.filename not in members and not info.is_dir() and
                stat.S_IFMT(mode) in (0, stat.S_IFREG) and not (info.flag_bits & 1) and
                info.compress_type in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED),
                'Duplicate, special or unsupported ZIP member')
        members[info.filename] = info
    manifest_info = members.get('manifest.json')
    require(manifest_info is not None and manifest_info.file_size <= MAX_MANIFEST, 'Missing or oversized manifest')
    manifest = json_object(z.read(manifest_info))
    require(manifest.get('schema') == SCHEMA and manifest.get('consistency') == 'live-double-read',
            'Unsupported backup format')
    entries = manifest.get('entries')
    validate_tree(entries)
    scope = manifest.get('scope')
    if scope != 'all-data':
        require(isinstance(scope, list) and bool(scope), 'Invalid manifest scope')
        roots = backup_scope(scope)
        require(roots == {p for p in entries if p.count('/') == 1}, 'Manifest scope mismatch')
    expected = {'manifest.json'}
    for path, entry in entries.items():
        if entry['type'] == 'file':
            name = archive_name(path)
            digest = entry.get('sha256')
            require(isinstance(digest, str) and len(digest) == 64 and
                    all(c in '0123456789abcdef' for c in digest), 'Invalid SHA-256')
            require(name in members and members[name].file_size == entry['size'],
                    f'Missing or inconsistent ZIP member: {path!r}')
            expected.add(name)
    require(set(members) == expected, 'Unexpected ZIP members')
    return manifest


def validate_archive(z):
    manifest = read_manifest(z)
    for path, entry in manifest['entries'].items():
        if entry['type'] == 'file':
            with z.open(archive_name(path)) as source:
                require(copy_and_hash(source, entry['size']) == entry['sha256'],
                        f'SHA-256 mismatch: {path!r}')
    return manifest


def verify(archive):
    with zipfile.ZipFile(archive) as z:
        return validate_archive(z)


def select_entries(entries, prefixes):
    if not prefixes or prefixes == ['/']:
        return set(entries)
    selected = set()
    for prefix in prefixes:
        safe_path(prefix)
        found = {p for p in entries if p == prefix or p.startswith(prefix + '/')}
        require(found, f'Restore selection not found: {prefix!r}')
        selected.update(found)
        parent = prefix.rsplit('/', 1)[0]
        while parent:
            selected.add(parent)
            parent = parent.rsplit('/', 1)[0]
    return selected


def restore(archive, output, prefixes=None):
    """Offline recovery to a new directory; never writes to the running device."""
    with zipfile.ZipFile(archive) as z:
        manifest = validate_archive(z)  # all members checked before any write
        entries = manifest['entries']
        selected = select_entries(entries, prefixes)
        output = Path(output)
        output.mkdir(mode=0o700)  # existing path, symlink or directory is rejected
        try:
            for path in sorted(selected, key=lambda p: (p.count('/'), p)):
                entry = entries[path]
                target = output.joinpath(*path[1:].split('/'))
                if entry['type'] == 'dir':
                    target.mkdir(mode=0o700)
                else:
                    fd = os.open(target, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
                    with os.fdopen(fd, 'wb') as sink, z.open(archive_name(path)) as source:
                        require(copy_and_hash(source, entry['size'], sink) == entry['sha256'],
                                f'SHA-256 mismatch during restore: {path!r}')
            return len(selected)
        except BaseException:
            shutil.rmtree(output)
            raise


def report(manifest):
    entries = manifest['entries']
    files = sum(e['type'] == 'file' for e in entries.values())
    print(f'Verified: {files} files, {len(entries) - files} directories, {validate_tree(entries)} bytes')
    print('Scope: ' + json.dumps(manifest['scope'], ensure_ascii=False))
    print('DATA only; NVS excluded. Live double-read is not an atomic snapshot.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='command', required=True)
    p = commands.add_parser('backup', help='Download DATA using the existing authenticated file API')
    p.add_argument('url')
    p.add_argument('output', type=Path)
    p.add_argument('--only', action='append', metavar='/DATA-ROOT-ENTRY', help='Back up only selected top-level DATA directories/files')
    p = commands.add_parser('verify', help='Validate every member and SHA-256')
    p.add_argument('archive', type=Path)
    p = commands.add_parser('restore', help='Recover verified files to a NEW directory on this computer')
    p.add_argument('archive', type=Path)
    p.add_argument('output', type=Path)
    p.add_argument('--only', action='append', metavar='/DATA/PATH', help='Select a complete logical directory or file')
    args = parser.parse_args()
    try:
        if args.command == 'backup':
            print('Use a trusted LAN. Pause automations and do not use or edit the device during backup.')
            device = Device(args.url)
            try:
                device.login(getpass.getpass('Web administrator password: '))
                report(backup(device, args.output, args.only))
            finally:
                device.logout()
        elif args.command == 'verify':
            report(verify(args.archive))
        else:
            print(f'Recovered {restore(args.archive, args.output, args.only)} entries locally; device unchanged.')
    except (OSError, ValueError, KeyError, TypeError, RuntimeError, zipfile.BadZipFile, BackupError) as err:
        print(f'Backup operation failed: {err}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
