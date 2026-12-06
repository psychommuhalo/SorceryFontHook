import hashlib
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from packages.packager.release_lock import (
    build_external_attestation,
    build_release_lock,
    verify_release_lock,
    write_canonical_json,
    write_deterministic_zip,
)
from packages.packager.incremental_tasks import LocalizationIdentity, localization_identity


class ReleaseLockTests(unittest.TestCase):
    def test_lock_cli_requires_authoritative_localization_root(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            package = self._make_package(root)
            metadata = root / "metadata.json"
            metadata.write_text("{}", encoding="utf-8")
            result = subprocess.run(
                [
                    sys.executable,
                    "packages/packager/release_lock.py",
                    "lock",
                    "--ci-evidence",
                    "--staging-root",
                    str(package),
                    "--metadata",
                    str(metadata),
                    "--output",
                    str(package / "release.lock.json"),
                ],
                cwd=Path(__file__).resolve().parents[1],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                check=False,
            )

            self.assertNotEqual(result.returncode, 0)
            self.assertIn("--localization-root", result.stdout)

    def _identity(self, root: Path) -> LocalizationIdentity:
        return LocalizationIdentity(
            root / "Localization", ("Sorcery1/rows.json",), "c" * 64
        )

    def _make_package(self, root):
        package = root / "SorceryFontHook"
        (package / "localization" / "payload").mkdir(parents=True)
        (package / "SorceryFontHook.dll").write_bytes(b"hook")
        (package / "localization" / "payload" / "common.bin").write_bytes(b"payload")
        return package

    def test_lock_hashes_every_package_file_except_itself(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            package = self._make_package(Path(temp_dir))
            lock_path = package / "release.lock.json"
            lock = build_release_lock(
                package,
                {
                    "inputs": {
                        "game": {"Sorcery!.exe": "a" * 64},
                        "obb": {"common.obb": "b" * 64},
                        "fonts": {},
                        "locale": {},
                        "tools": {},
                    },
                    "payload": {"containers": 5},
                },
                authoritative_localization=self._identity(package.parent),
            )
            write_canonical_json(lock_path, lock)

            self.assertEqual(lock["schema"], "sorceryfont-hook-release-lock/v1")
            self.assertEqual(
                [entry["path"] for entry in lock["package"]["files"]],
                [
                    "SorceryFontHook.dll",
                    "localization/payload/common.bin",
                ],
            )
            self.assertNotIn("release.lock.json", json.dumps(lock))
            verified = verify_release_lock(lock_path, package)
            self.assertEqual(verified["package"]["files"], lock["package"]["files"])

    def test_verification_rejects_modified_or_untracked_package_files(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            package = self._make_package(Path(temp_dir))
            lock_path = package / "release.lock.json"
            write_canonical_json(
                lock_path,
                build_release_lock(
                    package, {}, authoritative_localization=self._identity(package.parent)
                ),
            )

            (package / "SorceryFontHook.dll").write_bytes(b"edit")
            with self.assertRaisesRegex(ValueError, "hash mismatch"):
                verify_release_lock(lock_path, package)

            (package / "SorceryFontHook.dll").write_bytes(b"hook")
            (package / "unexpected.txt").write_text("not locked", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "file set"):
                verify_release_lock(lock_path, package)

    def test_lock_records_canonical_authoritative_localization_identity(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            package = self._make_package(Path(temp_dir))
            identity = LocalizationIdentity(
                root=Path(temp_dir) / "machine-local" / "Localization",
                paths=("Sorcery1/rows.json", "Sorcery2/rows.json"),
                digest="c" * 64,
            )

            lock = build_release_lock(package, {}, authoritative_localization=identity)

            self.assertEqual(
                lock["metadata"]["authoritative_localization"],
                {
                    "digest": "c" * 64,
                    "paths": ["Sorcery1/rows.json", "Sorcery2/rows.json"],
                },
            )
            self.assertNotIn("machine-local", json.dumps(lock))

            missing_identity = json.loads(json.dumps(lock))
            del missing_identity["metadata"]["authoritative_localization"]
            write_canonical_json(package / "release.lock.json", missing_identity)
            with self.assertRaisesRegex(ValueError, "authoritative Localization identity"):
                verify_release_lock(package / "release.lock.json", package)

            invalid = LocalizationIdentity(identity.root, ("../escape.json",), "bad")
            with self.assertRaisesRegex(ValueError, "authoritative Localization identity"):
                build_release_lock(package, {}, authoritative_localization=invalid)

            with self.assertRaises(TypeError):
                build_release_lock(package, {})

    def test_verify_cli_rejects_localization_copy_that_differs_from_lock_identity(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            package = self._make_package(root)
            localization = root / "Localization"
            translation = localization / "Sorcery1" / "rows.json"
            translation.parent.mkdir(parents=True)
            translation.write_text('{"value":"generation-a"}', encoding="utf-8")
            registry = package / "localization" / "paratranz-registry.json"
            registry.write_text(
                json.dumps({"translation_paths": ["Sorcery1/rows.json"]}),
                encoding="utf-8",
            )
            lock_path = package / "release.lock.json"
            write_canonical_json(
                lock_path,
                build_release_lock(
                    package,
                    {},
                    authoritative_localization=localization_identity(
                        localization, expected_paths=("Sorcery1/rows.json",)
                    ),
                ),
            )
            translation.write_text('{"value":"generation-b"}', encoding="utf-8")

            result = subprocess.run(
                [
                    sys.executable,
                    "packages/packager/release_lock.py",
                    "verify",
                    "--lock",
                    str(lock_path),
                    "--root",
                    str(package),
                    "--localization-root",
                    str(localization),
                    "--localization-registry",
                    str(registry),
                ],
                cwd=Path(__file__).resolve().parents[1],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                check=False,
            )

            self.assertNotEqual(result.returncode, 0)
            self.assertIn("authoritative Localization identity differs", result.stdout)

    def test_verification_requires_the_package_root_lock_path(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            package = self._make_package(root)
            external_lock = root / "external.lock.json"
            write_canonical_json(
                external_lock,
                build_release_lock(
                    package, {}, authoritative_localization=self._identity(root)
                ),
            )

            with self.assertRaisesRegex(ValueError, "must be the package root lock"):
                verify_release_lock(external_lock, package)

    def test_attestation_is_external_and_hashes_zip_and_lock(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            package = self._make_package(root)
            lock_path = package / "release.lock.json"
            write_canonical_json(
                lock_path,
                build_release_lock(
                    package, {}, authoritative_localization=self._identity(root)
                ),
            )
            archive = root / "SorceryFontHook.zip"
            write_deterministic_zip(root, archive)
            attestation_path = root / "SorceryFontHook.attestation.json"

            attestation = build_external_attestation(archive, lock_path, attestation_path)

            self.assertFalse(attestation_path.is_relative_to(package))
            self.assertEqual(
                attestation["zip"]["sha256"], hashlib.sha256(archive.read_bytes()).hexdigest()
            )
            self.assertEqual(attestation["zip"]["size"], archive.stat().st_size)
            self.assertEqual(
                attestation["release_lock"]["sha256"],
                hashlib.sha256(lock_path.read_bytes()).hexdigest(),
            )
            self.assertEqual(
                json.loads(attestation_path.read_text(encoding="utf-8")), attestation
            )

    def test_attestation_cli_accepts_optional_legacy_ci_evidence_marker(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            package = self._make_package(root)
            lock_path = package / "release.lock.json"
            write_canonical_json(
                lock_path,
                build_release_lock(
                    package, {}, authoritative_localization=self._identity(root)
                ),
            )
            archive = root / "SorceryFontHook.zip"
            write_deterministic_zip(root, archive)
            attestation = root / "SorceryFontHook.attestation.json"

            result = subprocess.run(
                [
                    sys.executable,
                    "packages/packager/release_lock.py",
                    "attestation",
                    "--zip",
                    str(archive),
                    "--lock",
                    str(lock_path),
                    "--output",
                    str(attestation),
                ],
                cwd=Path(__file__).resolve().parents[1],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                check=False,
            )

            self.assertEqual(result.returncode, 0, result.stdout)
            self.assertTrue(attestation.is_file())

            attestation.unlink()
            result = subprocess.run(
                [
                    sys.executable,
                    "packages/packager/release_lock.py",
                    "attestation",
                    "--ci-evidence",
                    "--zip",
                    str(archive),
                    "--lock",
                    str(lock_path),
                    "--output",
                    str(attestation),
                ],
                cwd=Path(__file__).resolve().parents[1],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                check=False,
            )

            self.assertEqual(result.returncode, 0, result.stdout)
            self.assertTrue(attestation.is_file())

            result = subprocess.run(
                [
                    sys.executable,
                    "packages/packager/release_lock.py",
                    "verify-attestation",
                    "--zip",
                    str(archive),
                    "--lock",
                    str(lock_path),
                    "--attestation",
                    str(attestation),
                ],
                cwd=Path(__file__).resolve().parents[1],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                check=False,
            )

            self.assertEqual(result.returncode, 0, result.stdout)

    def test_deterministic_zip_is_identical_for_isolated_trees(self):
        with tempfile.TemporaryDirectory() as first_temp, tempfile.TemporaryDirectory() as second_temp:
            first_root = Path(first_temp)
            second_root = Path(second_temp)
            for root in (first_root, second_root):
                package = self._make_package(root)
                write_canonical_json(
                    package / "release.lock.json",
                    build_release_lock(
                        package, {}, authoritative_localization=self._identity(root)
                    ),
                )
            first_archive = first_root / "SorceryFontHook.zip"
            second_archive = second_root / "SorceryFontHook.zip"
            write_deterministic_zip(first_root, first_archive)
            write_deterministic_zip(second_root, second_archive)

            self.assertEqual(
                hashlib.sha256(first_archive.read_bytes()).hexdigest(),
                hashlib.sha256(second_archive.read_bytes()).hexdigest(),
            )


if __name__ == "__main__":
    unittest.main()
