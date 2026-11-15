#!/usr/bin/env python3
"""Run the installed dreport engine with isolated data and command fixtures."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1] / "tools" / "dreport.d"


class DreportTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.share = self.root / "share"
        self.tmp = self.root / "tmp"
        self.output = self.root / "output"
        self.bin = self.root / "bin"
        self.tmp.mkdir()
        self.bin.mkdir()
        shutil.copytree(SOURCE, self.share)
        self.engine = self.root / "dreport"
        # Redirect installation constants without adding test-only runtime APIs.
        engine = (SOURCE / "dreport").read_text()
        engine = engine.replace(
            'DREPORT_SOURCE="/usr/share/dreport.d"',
            f'DREPORT_SOURCE="{self.share}"',
        )
        engine = engine.replace('TMP_DIR="/tmp"', f'TMP_DIR="{self.tmp}"')
        self.engine.write_text(engine)
        self.engine.chmod(0o755)
        self.env = dict(os.environ, PATH=f"{self.bin}:{os.environ['PATH']}")
        self.profile("user", 'printf payload > "$name_dir/payload"\n')

    def script(self, path, body):
        path.write_text("#!/bin/bash\n" + body)
        path.chmod(0o755)

    def profile(self, name, body):
        profile = self.share / f"pl_{name}.d"
        profile.mkdir(exist_ok=True)
        self.script(profile / "E1payload", body)
        return profile

    def run_dreport(self, *args, check=True):
        result = subprocess.run(
            [
                str(self.engine),
                "--name",
                "collection",
                "--dir",
                str(self.output),
                "--quiet",
                *args,
            ],
            env=self.env,
            text=True,
            capture_output=True,
            timeout=10,
        )
        if check:
            self.assertEqual(
                result.returncode, 0, result.stderr + result.stdout
            )
        return result

    def archive_members(self):
        with tarfile.open(self.output / "collection.tar.xz") as archive:
            return {
                member.name: archive.extractfile(member).read()
                for member in archive
                if member.isfile()
            }

    def real_core(self, data=b"original data"):
        # Exercise the installed plugin rather than a behavioral test double.
        profile = self.share / "pl_core.d"
        profile.mkdir()
        plugin = self.share / "plugins.d/corefile"
        plugin.chmod(
            0o755
        )  # Image installation makes plugin scripts executable.
        (profile / "E1corefile").symlink_to(plugin)
        core = self.root / "core quotes' $(false) with spaces\tand\ntrailing\n"
        core.write_bytes(data)
        return core

    def run_core(self, core, *args, check=True):
        return self.run_dreport(
            "--type", "core", "--path", str(core), *args, check=check
        )

    def assert_cleanup_channel_discarded(self):
        self.assertFalse(list(self.tmp.rglob(".dreport-cleanup.*")))

    def assert_no_job_scratch(self):
        self.assertFalse(list(self.tmp.glob(".dreport-job.*")))

    def test_real_core_retains_source_on_tar_failure(self):
        core = self.real_core()
        self.script(self.bin / "tar", "exit 42\n")
        self.assertNotEqual(self.run_core(core, check=False).returncode, 0)
        self.assertEqual(core.read_bytes(), b"original data")
        self.assert_no_job_scratch()
        self.assert_cleanup_channel_discarded()

    def test_real_core_retains_source_on_platform_package_failure(self):
        core = self.real_core()
        (self.share / "include.d/package").write_text(
            'package() { return "$RESOURCE_UNAVAILABLE"; }\n'
        )
        self.assertEqual(self.run_core(core, check=False).returncode, 2)
        self.assertEqual(core.read_bytes(), b"original data")
        self.assert_cleanup_channel_discarded()

    def test_real_core_removes_unchanged_source_only_after_packaging(self):
        core = self.real_core()
        self.script(
            self.bin / "tar",
            'test -f "$optional_path" || exit 91\n' 'exec /usr/bin/tar "$@"\n',
        )
        self.run_core(core)
        self.assertFalse(core.exists())
        members = self.archive_members()
        self.assertEqual(members["collection/" + core.name], b"original data")
        self.assertFalse(any(".dreport-cleanup." in name for name in members))
        self.assert_cleanup_channel_discarded()

    def test_real_core_retains_same_size_mutation_with_restored_mtime(self):
        core = self.real_core()
        stamp = self.root / "timestamp"
        stamp.touch()
        original = core.stat()
        os.utime(stamp, ns=(original.st_atime_ns, original.st_mtime_ns))
        self.env["CORE_TIMESTAMP_REFERENCE"] = str(stamp)
        self.script(
            self.bin / "tar",
            'printf "modified data" > "$optional_path"\n'
            'touch -r "$CORE_TIMESTAMP_REFERENCE" -- "$optional_path"\n'
            'exec /usr/bin/tar "$@"\n',
        )
        self.run_core(core)
        self.assertEqual(core.read_bytes(), b"modified data")
        self.assertEqual(core.stat().st_mtime_ns, original.st_mtime_ns)
        self.assertEqual(
            self.archive_members()["collection/" + core.name], b"original data"
        )
        self.assert_cleanup_channel_discarded()

    def test_real_core_retains_replaced_source(self):
        core = self.real_core()
        self.script(
            self.bin / "tar",
            'printf replacement > "$optional_path.new"\n'
            'mv -- "$optional_path.new" "$optional_path"\n'
            'exec /usr/bin/tar "$@"\n',
        )
        self.run_core(core)
        self.assertEqual(core.read_bytes(), b"replacement")
        self.assertEqual(
            self.archive_members()["collection/" + core.name], b"original data"
        )

    def test_real_core_retains_source_when_size_rejects_copy(self):
        data = os.urandom(8192)
        core = self.real_core(data)
        self.run_core(core, "--size", "1")
        self.assertEqual(core.read_bytes(), data)
        self.assertNotIn("collection/" + core.name, self.archive_members())
        self.assert_cleanup_channel_discarded()

    def test_real_core_retains_source_when_later_plugin_removes_copy(self):
        core = self.real_core()
        self.script(
            self.share / "pl_core.d/E9remove",
            'rm -- "$name_dir/${optional_path##*/}"\n',
        )
        self.run_core(core)
        self.assertEqual(core.read_bytes(), b"original data")
        self.assertNotIn("collection/" + core.name, self.archive_members())

    def test_real_core_retains_source_when_later_plugin_changes_copy(self):
        core = self.real_core()
        self.script(
            self.share / "pl_core.d/E9overwrite",
            'printf "replaced data" > "$name_dir/${optional_path##*/}"\n',
        )
        self.run_core(core)
        self.assertEqual(core.read_bytes(), b"original data")
        self.assertEqual(
            self.archive_members()["collection/" + core.name], b"replaced data"
        )

    def test_real_core_source_in_shared_tmp_is_not_removed(self):
        core = self.real_core()
        collection = self.tmp / "collection"
        collection.mkdir()
        inside = collection / core.name
        core.rename(inside)
        self.script(self.bin / "tar", "exit 42\n")
        self.assertNotEqual(self.run_core(inside, check=False).returncode, 0)
        self.assertEqual(inside.read_bytes(), b"original data")
        self.assert_cleanup_channel_discarded()

    def test_real_core_retains_source_if_cleanup_queue_cannot_be_created(self):
        core = self.real_core()
        self.script(
            self.bin / "mktemp",
            'case "$1" in */.dreport-cleanup.*) exit 73;; esac\n'
            'exec /usr/bin/mktemp "$@"\n',
        )
        self.assertNotEqual(self.run_core(core, check=False).returncode, 0)
        self.assertEqual(core.read_bytes(), b"original data")

    def test_default_archive_cleans_up_after_publication(self):
        self.run_dreport()
        self.assertEqual(
            self.archive_members()["collection/payload"], b"payload"
        )
        self.assertFalse((self.tmp / "collection").exists())
        self.assertFalse((self.tmp / "collection.tar.xz").exists())
        self.assertFalse(list(self.output.glob(".dreport.*")))

    def test_initialization_failure_is_nonzero(self):
        self.tmp.rmdir()
        self.tmp.write_text("not a directory")
        self.assertNotEqual(self.run_dreport(check=False).returncode, 0)

    def test_destination_failure_cleans_owned_collection(self):
        self.output.write_text("not a directory")
        self.assertNotEqual(self.run_dreport(check=False).returncode, 0)
        self.assert_no_job_scratch()

    def test_tar_failure_cleans_owned_collection(self):
        self.script(self.bin / "tar", "exit 42\n")
        self.assertNotEqual(self.run_dreport(check=False).returncode, 0)
        self.assert_no_job_scratch()
        self.assertFalse((self.tmp / "collection.tar.xz").exists())
        self.assertFalse(self.output.exists() and list(self.output.iterdir()))

    def test_zstd_pipeline_propagates_tar_failure(self):
        (self.share / "include.d/functions").write_text(
            (self.share / "include.d/functions")
            .read_text()
            .replace("${DUMP_COMPRESSION:-xz}", "${DUMP_COMPRESSION:-zstd}")
        )
        self.script(self.bin / "tar", "exit 42\n")
        self.script(self.bin / "zstd", "cat\n")
        self.assertNotEqual(self.run_dreport(check=False).returncode, 0)
        self.assert_no_job_scratch()
        self.assertFalse((self.tmp / "collection.tar.zst").exists())

    def test_compressor_failure_cleans_owned_collection(self):
        (self.share / "include.d/functions").write_text(
            (self.share / "include.d/functions")
            .read_text()
            .replace("${DUMP_COMPRESSION:-xz}", "${DUMP_COMPRESSION:-zstd}")
        )
        self.script(self.bin / "zstd", "cat > /dev/null; exit 17\n")
        self.assertNotEqual(self.run_dreport(check=False).returncode, 0)
        self.assert_no_job_scratch()

    def test_publication_failure_cleans_partial_archive_and_collection(self):
        self.script(self.bin / "mv", "exit 23\n")
        self.assertNotEqual(self.run_dreport(check=False).returncode, 0)
        self.assert_no_job_scratch()
        self.assertFalse((self.tmp / "collection.tar.xz").exists())
        self.assertFalse(list(self.output.iterdir()))

    def test_header_failure_cleans_partial_archive_and_collection(self):
        self.script(self.share / "include.d/gendumpheader", "exit 18\n")
        self.assertNotEqual(self.run_dreport(check=False).returncode, 0)
        self.assert_no_job_scratch()
        self.assertFalse((self.tmp / "collection.tar.xz").exists())

    def test_extension_failure_propagates(self):
        (self.share / "include.d/package").write_text(
            'package() { return "$RESOURCE_UNAVAILABLE"; }\n'
        )
        self.assertEqual(self.run_dreport(check=False).returncode, 2)
        self.assert_no_job_scratch()

    def test_repeated_failed_cores_do_not_accumulate_copies(self):
        core = self.real_core(b"core bytes" * 1024)
        self.script(self.bin / "tar", "exit 42\n")
        for attempt in range(5):
            self.assertNotEqual(
                self.run_core(
                    core, "--name", f"attempt{attempt}", check=False
                ).returncode,
                0,
            )
            self.assertEqual(core.read_bytes(), b"core bytes" * 1024)
            self.assert_no_job_scratch()
        self.assertFalse(list(core.parent.glob(".dreport-core-recovered.*")))

    def test_failed_core_recovers_sole_copy_after_source_disappears(self):
        core = self.real_core()
        self.script(self.bin / "tar", 'rm -- "$optional_path"; exit 42\n')
        self.assertNotEqual(self.run_core(core, check=False).returncode, 0)
        self.assertFalse(core.exists())
        recovered = list(core.parent.glob(".dreport-core-recovered.*"))
        self.assertEqual(len(recovered), 1)
        self.assertEqual(recovered[0].read_bytes(), b"original data")
        self.assert_no_job_scratch()

    def test_failed_core_recovery_does_not_overwrite_changed_source(self):
        core = self.real_core()
        self.script(
            self.bin / "tar", 'printf changed > "$optional_path"; exit 42\n'
        )
        self.assertNotEqual(self.run_core(core, check=False).returncode, 0)
        self.assertEqual(core.read_bytes(), b"changed")
        recovered = list(core.parent.glob(".dreport-core-recovered.*"))
        self.assertEqual(len(recovered), 1)
        self.assertEqual(recovered[0].read_bytes(), b"original data")
        self.assert_no_job_scratch()

    def test_unwritable_recovery_retains_only_exceptional_core(self):
        core = self.real_core()
        self.script(self.bin / "tar", 'rm -- "$optional_path"; exit 42\n')
        self.script(
            self.bin / "mktemp",
            'case "$*" in *.dreport-core-recovered.*) exit 73;; esac\n'
            'exec /usr/bin/mktemp "$@"\n',
        )
        result = self.run_core(core, check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("retaining", result.stderr)
        retained = [p for p in self.tmp.rglob("*") if p.is_file()]
        self.assertEqual(len(retained), 1)
        self.assertEqual(retained[0].read_bytes(), b"original data")
        self.assert_cleanup_channel_discarded()

    def test_failure_does_not_clean_another_active_job_with_same_name(self):
        marker = self.root / "active-path"
        release = self.root / "release"
        slot = self.root / "first-job"
        self.env.update(
            ACTIVE_PATH=str(marker), RELEASE=str(release), FIRST_JOB=str(slot)
        )
        self.profile(
            "user",
            'printf payload > "$name_dir/payload"\n'
            'if mkdir "$FIRST_JOB" 2>/dev/null; then\n'
            ' printf "%s" "$name_dir" > "$ACTIVE_PATH"\n'
            ' while [ ! -e "$RELEASE" ]; do sleep 0.02; done\n'
            "fi\n",
        )
        self.script(self.bin / "tar", "exit 42\n")
        process = subprocess.Popen(
            [
                str(self.engine),
                "--name",
                "collection",
                "--dir",
                str(self.output),
                "--quiet",
            ],
            env=self.env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            import time

            deadline = time.monotonic() + 5
            while not marker.exists() and time.monotonic() < deadline:
                time.sleep(0.01)
            self.assertTrue(marker.exists())
            active = Path(marker.read_text())
            self.assertNotEqual(self.run_dreport(check=False).returncode, 0)
            self.assertEqual((active / "payload").read_bytes(), b"payload")
        finally:
            release.touch()
            process.communicate(timeout=5)
        self.assertNotEqual(process.returncode, 0)
        self.assert_no_job_scratch()

    def test_archive_name_cannot_escape_private_job(self):
        result = self.run_dreport("--name", "../outside", check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((self.root / "outside").exists())
        self.assert_no_job_scratch()

    def test_optional_plugin_failure_keeps_other_diagnostics(self):
        self.script(self.share / "pl_user.d/E0failure", "exit 11\n")
        self.run_dreport()
        self.assertEqual(
            self.archive_members()["collection/payload"], b"payload"
        )

    def test_installed_custom_profile_runs_in_priority_order(self):
        profile = self.profile(
            "custom_1", 'printf first >> "$name_dir/order"\n'
        )
        self.script(
            profile / "E2later", 'printf second >> "$name_dir/order"\n'
        )
        self.run_dreport("--type", "custom_1")
        self.assertEqual(
            self.archive_members()["collection/order"], b"firstsecond"
        )

    def test_empty_installed_profile_is_valid(self):
        (self.share / "pl_empty.d").mkdir()
        self.run_dreport("--type", "empty")
        members = self.archive_members()
        self.assertIn(
            b"Type:          empty", members["collection/summary.log"]
        )
        self.assertNotIn("collection/dreport.log", members)

    def test_missing_profile_falls_back_to_summary(self):
        self.run_dreport("--type", "missing")
        members = self.archive_members()
        self.assertIn(
            b"Type:          summary", members["collection/summary.log"]
        )
        self.assertNotIn("collection/payload", members)

    def test_profile_path_traversal_cannot_run_plugin(self):
        self.run_dreport("--type", "../../pl_user")
        self.assertNotIn("collection/payload", self.archive_members())

    def test_core_pid_preparation_reaches_all_plugins(self):
        self.profile("core", 'printf "%s" "$pid" > "$name_dir/pid"\n')
        self.run_dreport(
            "--type",
            "core",
            "--path",
            "/var/lib/systemd/coredump/core.test.0.bootid.321.1000000",
        )
        self.assertEqual(self.archive_members()["collection/pid"], b"321")

    def test_elog_preparation_reaches_all_plugins(self):
        self.script(self.bin / "busctl", "printf 'as 1 \"_PID=456\"'\n")
        self.profile(
            "elog", 'printf "%s:%s" "$pid" "$elog_id" > "$name_dir/elog"\n'
        )
        self.run_dreport(
            "--type", "elog", "--path", "/xyz/openbmc_project/logging/entry/99"
        )
        self.assertEqual(self.archive_members()["collection/elog"], b"456:99")

    def test_request_snapshot_is_archived_without_evaluation(self):
        marker = self.root / "executed"
        value = f"quote'\"=\nnew line $(touch {marker}); `touch {marker}`"
        snapshot = {
            "version": 1,
            "requested": {
                "DumpType": value,
                "FilePath": "",
                "ErrorType": None,
                "EventId": "42",
                "OriginatorId": "one=two",
                "OriginatorType": "external",
            },
            "effective": {"collectionProfile": "user"},
        }
        self.run_dreport("--extra", json.dumps(snapshot))
        members = self.archive_members()
        self.assertEqual(
            json.loads(members["collection/createdump_params.json"]), snapshot
        )
        self.assertFalse(marker.exists())

    def test_request_snapshot_reaches_empty_custom_profile(self):
        (self.share / "pl_empty.d").mkdir()
        self.run_dreport("--type", "empty", "--extra", '{"requested":{}}')
        self.assertIn(
            "collection/createdump_params.json", self.archive_members()
        )


if __name__ == "__main__":
    unittest.main()
