#!/usr/bin/env python3
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import data_backup
import data_restore as restore

CAPACITY = 3 * 1024 * 1024
CLUSTER = 4096


def archive(path, tree, scope='all-data', *, invalid_hash=None):
    entries = {}
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
        for name, content in tree.items():
            if content is None:
                entries[name] = {'type': 'dir'}
            else:
                sha = hashlib.sha256(content).hexdigest()
                entries[name] = {'type': 'file', 'size': len(content),
                                 'sha256': '0' * 64 if name == invalid_hash else sha}
                z.writestr(data_backup.archive_name(name), content)
        z.writestr('manifest.json', json.dumps({'schema': data_backup.SCHEMA,
            'consistency': 'live-double-read', 'scope': scope, 'entries': entries}))
    return path


class RestoreTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.current_tree = {'/memory': None, '/memory/profile.md': b'current',
            '/memory/stale.json': b'{}', '/sessions': None, '/sessions/index.json': b'current index',
            '/inbox': None, '/inbox/webim': None, '/inbox/webim/photo.jpg': b'photo',
            '/inbox/telegram': None, '/inbox/telegram/photo.jpg': b'tg',
            '/inbox/readme.txt': b'keep', '/skills': None, '/skills/custom': None}
        self.recovery_tree = {'/memory': None, '/memory/profile.md': b'earlier',
            '/memory/facts.json': b'[]', '/memory/empty': None, '/sessions': None,
            '/sessions/index.json': b'older index'}
        self.current = archive(self.root / 'current.zip', self.current_tree)
        self.recovery = archive(self.root / 'recovery.zip', self.recovery_tree)
        self.output = self.root / 'prepared'

    def plan(self, only=('/memory',), *, all_data=False, capacity=CAPACITY, cluster=CLUSTER):
        return restore.plan_restore(self.current, self.recovery, only, all_data, capacity, cluster)

    def prepare(self, plan=None, only=('/memory',), *, all_data=False, capacity=CAPACITY):
        plan = plan or self.plan(only, all_data=all_data, capacity=capacity)
        return restore.prepare_restore(self.current, self.recovery, self.output, only,
                                       all_data, capacity, CLUSTER, plan['plan_id'])

    def test_selective_plan_and_prepare(self):
        plan = self.plan()
        self.assertEqual(plan['changes']['remove'], ['/memory/stale.json'])
        self.assertEqual(plan['changes']['replace'], ['/memory/profile.md'])
        self.assertEqual(plan['changes']['add'], ['/memory/empty', '/memory/facts.json'])
        self.assertTrue(plan['capacity']['fits_estimate'])
        before = (self.current.read_bytes(), self.recovery.read_bytes())
        self.assertEqual(self.prepare(plan), plan)
        self.assertEqual(restore.verify_prepared(self.output), plan)
        data = self.output / 'data'
        self.assertEqual((data / 'memory/profile.md').read_bytes(), b'earlier')
        self.assertFalse((data / 'memory/stale.json').exists())
        self.assertTrue((data / 'memory/empty').is_dir())
        self.assertEqual((data / 'sessions/index.json').read_bytes(), b'current index')
        self.assertEqual((data / 'inbox/webim/photo.jpg').read_bytes(), b'photo')
        self.assertTrue((data / 'skills/custom').is_dir())
        self.assertEqual((self.current.read_bytes(), self.recovery.read_bytes()), before)

    def test_full_replacement_is_explicit(self):
        plan = self.plan(None, all_data=True)
        self.assertEqual(plan['replace_roots'], 'all-data')
        self.assertIn('/inbox/webim/photo.jpg', plan['changes']['remove'])
        self.prepare(plan, None, all_data=True)
        self.assertEqual(set(restore.verify_prepared(self.output)['entries']), set(self.recovery_tree))

    def test_scoped_recovery_and_full_requirement(self):
        self.recovery = archive(self.root / 'scoped.zip',
            {p: v for p, v in self.recovery_tree.items() if p.startswith('/memory')}, ['/memory'])
        self.assertTrue(self.plan()['capacity']['fits_estimate'])
        with self.assertRaises(data_backup.BackupError):
            self.plan(None, all_data=True)
        with self.assertRaises(data_backup.BackupError):
            self.plan(('/sessions',))

    def test_current_must_be_full(self):
        self.current = archive(self.root / 'partial-current.zip', {'/memory': None}, ['/memory'])
        with self.assertRaises(data_backup.BackupError):
            self.plan()
        self.assertFalse(self.output.exists())

    def test_explicit_root_selection(self):
        for selection in (None, (), ('/memory/profile.md',), ('/missing',)):
            with self.subTest(selection=selection), self.assertRaises(data_backup.BackupError):
                self.plan(selection)
        with self.assertRaises(data_backup.BackupError):
            self.plan(('/memory',), all_data=True)

    def test_cross_archive_case_collision(self):
        self.recovery = archive(self.root / 'collision.zip', {'/Memory': None, '/Memory/f': b'x'}, ['/Memory'])
        with self.assertRaisesRegex(data_backup.BackupError, 'collision'):
            self.plan(('/Memory',))

    def test_changed_plan_rejected(self):
        plan = self.plan()
        # Same-size payload change must invalidate a reviewed plan.
        changed = dict(self.recovery_tree, **{'/memory/profile.md': b'changed'})
        self.recovery = archive(self.root / 'changed.zip', changed)
        with self.assertRaisesRegex(data_backup.BackupError, 'Plan changed'):
            self.prepare(plan)
        self.assertFalse(self.output.exists())

    def test_capacity_includes_cluster_and_directory_cost(self):
        plan = self.plan(capacity=CLUSTER)
        self.assertLess(plan['capacity']['file_bytes'], CLUSTER)
        self.assertFalse(plan['capacity']['fits_estimate'])
        with self.assertRaisesRegex(data_backup.BackupError, 'capacity'):
            self.prepare(plan, capacity=CLUSTER)
        self.assertFalse(self.output.exists())
        with self.assertRaises(data_backup.BackupError):
            self.plan(cluster=4095)

    def test_archive_sha_mismatch(self):
        self.recovery = archive(self.root / 'bad.zip', self.recovery_tree, invalid_hash='/sessions/index.json')
        with self.assertRaisesRegex(data_backup.BackupError, 'SHA-256 mismatch'):
            self.plan()
        self.assertFalse(self.output.exists())

    def test_existing_destination_preserved(self):
        self.output.mkdir()
        marker = self.output / 'marker'
        marker.write_bytes(b'keep')
        with self.assertRaises(FileExistsError):
            self.prepare()
        self.assertEqual(marker.read_bytes(), b'keep')

    def test_failed_materialization_removes_only_new_output(self):
        plan = self.plan()
        with mock.patch.object(restore, 'copy_and_hash', side_effect=OSError('injected read failure')):
            with self.assertRaises(OSError):
                self.prepare(plan)
        self.assertFalse(self.output.exists())
        self.assertTrue(self.current.exists() and self.recovery.exists())

    def test_same_size_prepared_corruption(self):
        self.prepare()
        (self.output / 'data/memory/profile.md').write_bytes(b'changed')
        with self.assertRaisesRegex(data_backup.BackupError, 'SHA-256'):
            restore.verify_prepared(self.output)

    def test_unexpected_and_missing_entries(self):
        self.prepare()
        unexpected = self.output / 'data/extra'
        unexpected.write_bytes(b'')
        with self.assertRaisesRegex(data_backup.BackupError, 'Unexpected'):
            restore.verify_prepared(self.output)
        unexpected.unlink()
        (self.output / 'data/memory/empty').rmdir()
        with self.assertRaisesRegex(data_backup.BackupError, 'incomplete'):
            restore.verify_prepared(self.output)

    def test_symlink_is_not_a_file(self):
        self.prepare()
        path = self.output / 'data/memory/profile.md'
        path.unlink()
        path.symlink_to(self.current)
        with self.assertRaisesRegex(data_backup.BackupError, 'Invalid restored file'):
            restore.verify_prepared(self.output)

    def test_invalid_completion_record(self):
        self.prepare()
        path = self.output / 'restore-plan.json'
        plan = json.loads(path.read_text())
        plan['capacity']['usable_bytes'] += CLUSTER
        path.write_text(json.dumps(plan))
        with self.assertRaisesRegex(data_backup.BackupError, 'digest mismatch'):
            restore.verify_prepared(self.output)
        path.unlink()
        with self.assertRaises(data_backup.BackupError):
            restore.verify_prepared(self.output)

    def test_inventory_does_not_infer_ownership(self):
        report = restore.inventory(self.current)
        self.assertEqual(report['scope'], 'all-data')
        self.assertEqual(report['groups']['/inbox']['files'], 3)
        self.assertEqual(report['inbox']['/inbox/webim']['bytes'], 5)
        self.assertEqual(report['inbox']['/inbox/telegram']['bytes'], 2)
        self.assertEqual(report['inbox']['/inbox']['bytes'], 4)
        self.assertEqual(report['deletion_candidates'], [])


if __name__ == '__main__':
    unittest.main()
