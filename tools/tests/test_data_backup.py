import hashlib
import hmac
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import sys
import tempfile
import threading
import unittest
import urllib.parse
import warnings
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import data_backup as b


class FakeDevice:
    def __init__(self):
        self.files = {'/memory/user.md': 'Тест 🇱🇻'.encode(), '/sessions/log.bin': bytes(range(256)),
                      '/zero': b'', **{f'/many/entry-{i}': b'x' for i in range(65)}}
        self.dirs = {'/memory', '/sessions', '/many', '/empty'}
        self.nonce = bytes(range(32))
        self.salt = bytes(range(16))
        self.logged_in = False
        self.busy = False
        self.damaged = False
        self.damaged_directory = None
        self.changed_path = None
        self.truncate = False
        self.reads = {}
        self.methods = []
        self.boot = 'test-boot'
        self.redirect = False

    def handler(self):
        fixture = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def send(self, value, code=200, headers=None):
                raw = value if isinstance(value, bytes) else json.dumps(value).encode()
                self.send_response(code)
                self.send_header('Content-Length', str(len(raw)))
                for key, value in (headers or {}).items():
                    self.send_header(key, value)
                self.end_headers()
                self.wfile.write(raw)

            def do_POST(self):
                fixture.methods.append(('POST', self.path))
                body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
                if self.path == '/api/auth/login':
                    verifier = hashlib.pbkdf2_hmac('sha256', b'password12345', fixture.salt, 120000)
                    valid = body == {'challenge': fixture.nonce.hex(),
                                     'proof': hmac.new(verifier, fixture.nonce, hashlib.sha256).hexdigest()}
                    fixture.logged_in = valid
                    self.send({'ok': valid}, 200 if valid else 401,
                              {'Set-Cookie': 'espclaw_session=test; Path=/; HttpOnly'})
                elif self.path == '/api/auth/logout':
                    fixture.logged_in = False
                    self.send({'ok': True})
                else:
                    self.send({}, 405)

            def do_GET(self):
                fixture.methods.append(('GET', self.path))
                u = urllib.parse.urlsplit(self.path)
                if u.path == '/api/auth/status':
                    return self.send({'configured': True})
                if u.path == '/api/auth/challenge':
                    return self.send({'challenge': fixture.nonce.hex(), 'salt': fixture.salt.hex(),
                                      'iterations': 120000})
                if not fixture.logged_in or self.headers.get('Cookie') != 'espclaw_session=test':
                    return self.send({}, 401)
                if u.path == '/api/status':
                    return self.send({'boot_id': fixture.boot, 'snapshot': {'stale': False},
                                      'agent': {'phase': 'waiting_llm' if fixture.busy else 'idle',
                                                'queue_size': 0, 'messages_processed': 42, 'tool_calls': 2},
                                      'storage': {'filesystem': {'mounted': True}},
                                      'llm': {'last_request_status': 'success'}})
                if u.path == '/api/files':
                    q = urllib.parse.parse_qs(u.query)
                    path, offset, limit = q['path'][0], int(q['offset'][0]), int(q['limit'][0])
                    children = []
                    for p in sorted(fixture.dirs | set(fixture.files)):
                        if p.rsplit('/', 1)[0] == path.rstrip('/'):
                            is_dir = p in fixture.dirs
                            children.append({'path': p, 'name': p.rsplit('/', 1)[1], 'is_dir': is_dir,
                                             'size': 0 if is_dir else len(fixture.files[p]),
                                             'accessible': True, 'invalid_name': False})
                    return self.send({'path': path, 'offset': offset, 'limit': limit,
                                      'total': len(children), 'entries': children[offset:offset+limit],
                                      'has_more': offset + limit < len(children),
                                      'invalid_count': int(fixture.damaged or fixture.damaged_directory == path), 'inaccessible_count': 0})
                if u.path.startswith('/files/'):
                    p = urllib.parse.unquote(u.path[6:])
                    if fixture.redirect:
                        return self.send(b'', 302, {'Location': 'http://127.0.0.1:1/leak'})
                    data = fixture.files[p]
                    fixture.reads[p] = fixture.reads.get(p, 0) + 1
                    if p == fixture.changed_path and fixture.reads[p] > 1:
                        data = b'Z' * len(data)
                    if fixture.truncate and p == '/memory/user.md':
                        data = data[:-1]
                    return self.send(data)
                self.send({}, 404)

        return Handler


class BackupTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.fake = FakeDevice()
        self.server = ThreadingHTTPServer(('127.0.0.1', 0), self.fake.handler())
        thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        thread.start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.device = b.Device(f'http://127.0.0.1:{self.server.server_port}')
        self.device.login('password12345')
        self.addCleanup(self.device.logout)

    def save(self):
        path = self.root / 'backup.zip'
        result = b.backup(self.device, path)
        return path, result

    def test_roundtrip(self):
        path, manifest = self.save()
        self.assertEqual(len(manifest['entries']), len(self.fake.dirs) + len(self.fake.files))
        self.assertEqual(b.verify(path), manifest)
        self.assertTrue(all(n == 2 for n in self.fake.reads.values()))
        out = self.root / 'recovered'
        self.assertEqual(b.restore(path, out, ['/memory', '/empty']), 3)
        self.assertEqual((out / 'memory/user.md').read_bytes(), self.fake.files['/memory/user.md'])
        self.assertTrue((out / 'empty').is_dir())
        self.assertFalse((out / 'sessions').exists())
        full = self.root / 'full'
        b.restore(path, full)
        for p, data in self.fake.files.items():
            self.assertEqual((full / p[1:]).read_bytes(), data)
        self.assertTrue(any('offset=64' in u for m, u in self.fake.methods if '/api/files?' in u))
        self.assertEqual([u for m, u in self.fake.methods if m == 'POST'], ['/api/auth/login'])

    def test_scoped_backup_excludes_damaged_subtree(self):
        self.fake.damaged_directory = '/many'
        out = self.root / 'scope.zip'
        manifest = b.backup(self.device, out, ['/memory', '/empty'])
        self.assertEqual(manifest['scope'], ['/empty', '/memory'])
        self.assertEqual(set(manifest['entries']), {'/memory', '/memory/user.md', '/empty'})
        self.assertFalse(any('/many' in p for p in self.fake.reads))
        self.assertEqual(b.verify(out), manifest)

    def test_reject_missing_scope(self):
        out = self.root / 'scope.zip'
        with self.assertRaises(b.BackupError):
            b.backup(self.device, out, ['/not-found'])
        self.assertFalse(out.exists())

    def test_reject_same_size_change(self):
        self.fake.changed_path = '/memory/user.md'
        self.assert_failed_backup()

    def test_reject_damage(self):
        self.fake.damaged = True
        self.assert_failed_backup()

    def test_reject_busy(self):
        self.fake.busy = True
        self.assert_failed_backup()

    def test_reject_truncated_download(self):
        self.fake.truncate = True
        self.assert_failed_backup()

    def test_reject_redirect(self):
        self.fake.redirect = True
        self.assert_failed_backup()

    def assert_failed_backup(self):
        path = self.root / 'backup.zip'
        with self.assertRaises((b.BackupError, OSError)):
            b.backup(self.device, path)
        self.assertFalse(path.exists())

    def test_never_overwrite(self):
        path = self.root / 'backup.zip'
        path.write_bytes(b'old')
        with self.assertRaises(FileExistsError):
            b.backup(self.device, path)
        self.assertEqual(path.read_bytes(), b'old')
        path.unlink()
        path, _ = self.save()
        output = self.root / 'existing'
        output.mkdir()
        (output / 'sentinel').write_text('keep')
        with self.assertRaises(FileExistsError):
            b.restore(path, output)
        self.assertEqual((output / 'sentinel').read_text(), 'keep')

    def test_bad_digest(self):
        path, _ = self.save()
        bad = self.root / 'bad.zip'
        with zipfile.ZipFile(path) as old, zipfile.ZipFile(bad, 'w') as new:
            for i in old.infolist():
                data = old.read(i)
                if i.filename == 'data/memory/user.md':
                    data = b'X' * len(data)
                new.writestr(i.filename, data)
        output = self.root / 'bad_restore'
        with self.assertRaises(b.BackupError):
            b.restore(bad, output)
        self.assertFalse(output.exists())

    def test_duplicate_member(self):
        path, _ = self.save()
        with warnings.catch_warnings(), zipfile.ZipFile(path, 'a') as z:
            warnings.simplefilter('ignore')
            z.writestr('data/zero', b'')
        with self.assertRaises(b.BackupError):
            b.verify(path)

    def test_extra_member(self):
        path, _ = self.save()
        with zipfile.ZipFile(path, 'a') as z:
            z.writestr('../outside', b'bad')
        with self.assertRaises(b.BackupError):
            b.verify(path)


class PathTest(unittest.TestCase):
    def test_paths(self):
        self.assertEqual(b.safe_path('/memory/Профиль.md'), '/memory/Профиль.md')
        for p in ['/../secret', '/a//b', '/a/./b', '/a\\b', '/NUL.txt', '/a.', '/a ', '/\x00', '/a?' ]:
            with self.subTest(p=p), self.assertRaises(b.BackupError):
                b.safe_path(p)

    def test_collision(self):
        with self.assertRaises(b.BackupError):
            b.validate_tree({'/A': {'type': 'dir'}, '/a': {'type': 'dir'}})

    def test_missing_parent(self):
        with self.assertRaises(b.BackupError):
            b.validate_tree({'/a/b': {'type': 'file', 'size': 1}})

    def test_bounds(self):
        with self.assertRaises(b.BackupError):
            b.validate_tree({'/a': {'type': 'file', 'size': b.MAX_BYTES + 1}})

    def test_duplicate_json(self):
        with self.assertRaises(b.BackupError):
            b.json_object('{"a":1,"a":2}')


if __name__ == '__main__':
    unittest.main()
