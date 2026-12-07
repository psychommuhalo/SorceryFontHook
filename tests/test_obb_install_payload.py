from __future__ import annotations

import hashlib
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from contextlib import nullcontext
from pathlib import Path
from unittest.mock import patch

from packages.packager.incremental_tasks import localization_identity


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().upper()


def _write_obb(path: Path, entries: list[tuple[str, bytes, bool]]) -> None:
    records: list[dict[str, object]] = []
    output = bytearray(b"AP_Pack!" + b"\0" * 8)
    for name, decoded, compressed in entries:
        packed = zlib.compress(decoded, level=9) if compressed else decoded
        record: dict[str, object] = {
            "name": name,
            "name_bytes": name.encode("utf-8"),
            "data_offset": len(output),
            "packed": packed,
            "decoded_size": len(decoded),
        }
        output.extend(packed)
        output.extend(b"\0" * (-len(output) % 16))
        records.append(record)
    for record in records:
        record["name_offset"] = len(output)
        output.extend(record["name_bytes"])
    output.extend(b"\0" * (-len(output) % 16))
    table_offset = len(output)
    for record in records:
        output.extend(
            struct.pack(
                "<IIIII",
                record["name_offset"],
                len(record["name_bytes"]),
                record["data_offset"],
                len(record["packed"]),
                record["decoded_size"],
            )
        )
    struct.pack_into("<II", output, 8, len(output), table_offset)
    path.write_bytes(output)


class ObbInstallPayloadTests(unittest.TestCase):
    def test_direct_script_entrypoint_works_outside_repository(self) -> None:
        script = Path(__file__).resolve().parents[1] / 'packages/packager/build_obb_install_payload.py'
        with tempfile.TemporaryDirectory() as temporary:
            result = subprocess.run([sys.executable, str(script), '--help'], cwd=temporary,
                                    capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('usage:', result.stdout)

    def test_incremental_member_primitives_encode_and_compose_verified_manifest(self) -> None:
        from packages.packager.build_obb_install_payload import (
            encode_payload_member,
            payload_member_inputs,
            prepare_payload,
            verify_payload_source,
            write_payload_manifest,
        )

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, localized, supported = self._fixture(root)
            decoded = localized / "common" / "folder" / "你好.json"
            decoded.parent.mkdir(parents=True)
            decoded.write_bytes(b"incremental member" * 20)
            packed = root / "member.zlib"
            manifest = root / "install.manifest"
            member = "common/folder/你好.json"

            with self._identity_patch(original, supported):
                context = prepare_payload(original, (member,))
                self.assertEqual(payload_member_inputs(context, member)["policy"], "zlib")
                encode_payload_member(context, member, decoded, packed)
                report = write_payload_manifest(
                    context,
                    ({"member": member, "decoded": decoded, "packed": packed},),
                    manifest,
                )
                verify_payload_source(context)

            self.assertEqual(report["status"], "verified")
            self.assertEqual(report["replacements"], 1)
            self.assertEqual(zlib.decompress(packed.read_bytes()), decoded.read_bytes())
            self.assertIn(b"common.obb", manifest.read_bytes())

            packed.write_bytes(zlib.compress(b"different payload", level=9))
            with self.assertRaisesRegex(ValueError, "packed and decoded payload differ"):
                write_payload_manifest(
                    context,
                    ({"member": member, "decoded": decoded, "packed": packed},),
                    manifest,
                )

    def _make_directory_link(self, link: Path, target: Path):
        if sys.platform != "win32":
            link.symlink_to(target, target_is_directory=True)
            return link.unlink
        result = subprocess.run(
            ["cmd", "/d", "/u", "/c", "mklink", "/J", str(link), str(target)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            encoding="utf-16-le",
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stdout.strip())
        return link.rmdir

    def _fixture(
        self,
        root: Path,
        common_entries: list[tuple[str, bytes, bool]] | None = None,
    ) -> tuple[Path, Path, dict[str, tuple[int, str]]]:
        original = root / "game"
        localized = root / "localized"
        original.mkdir()
        localized.mkdir()
        (original / "Sorcery!.exe").write_bytes(b"fixture game executable")
        (original / "zlib1.dll").write_bytes(b"supported zlib")
        entries_by_obb = {
            "common.obb": common_entries
            or [
                ("folder/\u4f60\u597d.json", b"original compressed" * 16, True),
                ("plain.bin", b"original raw", False),
            ],
            "s1.obb": [("s1.json", b"s1", False)],
            "s1_stub.obb": [("s1_stub.json", b"s1 stub" * 8, True)],
            "s2.obb": [("s2.json", b"s2", False)],
            "s2_stub.obb": [("s2_stub.json", b"s2 stub" * 8, True)],
        }
        supported: dict[str, tuple[int, str]] = {}
        for name, entries in entries_by_obb.items():
            path = original / name
            _write_obb(path, entries)
            data = path.read_bytes()
            supported[name] = (len(data), _sha256(data))
        return original, localized, supported

    def _identity_patch(self, original: Path, supported: dict[str, tuple[int, str]]):
        return nullcontext()

    def test_builds_deterministic_precompressed_payload_without_copying_obbs(self) -> None:
        from packages.packager.build_obb_install_payload import build_payload

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, localized, supported = self._fixture(root)
            compressed = b"localized compressed \xe4\xb8\xad\xe6\x96\x87" * 20
            raw = b"localized raw bytes"
            (localized / "common" / "folder").mkdir(parents=True)
            (localized / "common" / "folder" / "\u4f60\u597d.json").write_bytes(compressed)
            (localized / "common" / "plain.bin").write_bytes(raw)

            with self._identity_patch(original, supported):
                first = build_payload(original, localized, root / "package-a")
                second = build_payload(original, localized, root / "package-b")

            first_root = root / "package-a"
            second_root = root / "package-b"
            first_files = {
                path.relative_to(first_root).as_posix(): path.read_bytes()
                for path in first_root.rglob("*")
                if path.is_file()
            }
            second_files = {
                path.relative_to(second_root).as_posix(): path.read_bytes()
                for path in second_root.rglob("*")
                if path.is_file()
            }
            self.assertEqual(first_files, second_files)
            self.assertEqual(first["replacements"], 2)
            self.assertEqual(first["containers"], 1)
            self.assertEqual(first["authoritative_localization"], localization_identity(localized).manifest())
            self.assertFalse(any(path.suffix == ".obb" for path in first_root.rglob("*")))

            compressed_blob = (
                first_root
                / "localization"
                / "payload"
                / "common"
                / "folder"
                / "\u4f60\u597d.json.zlib"
            ).read_bytes()
            raw_blob = (
                first_root / "localization" / "payload" / "common" / "plain.bin.raw"
            ).read_bytes()
            self.assertEqual(zlib.decompress(compressed_blob), compressed)
            self.assertEqual(raw_blob, raw)

            manifest = (first_root / "localization" / "install.manifest").read_bytes()
            self.assertNotIn(b"\n", manifest.replace(b"\r\n", b""))
            manifest.decode("ascii")
            lines = manifest.decode("ascii").splitlines()
            self.assertEqual(lines[0], "schema\tsorcery-font-hook-obb-install/v1")
            self.assertEqual(lines[1], "release\t1")
            self.assertEqual(
                [line.split("\t")[1] for line in lines if line.startswith("obb\t")],
                ["common.obb"],
            )
            replacements = [line.split("\t") for line in lines if line.startswith("replace\t")]
            self.assertEqual(
                [(fields[1], fields[2]) for fields in replacements],
                [("common.obb", "folder/%E4%BD%A0%E5%A5%BD.json"), ("common.obb", "plain.bin")],
            )
            self.assertEqual(replacements[0][3], "localization/payload/common/folder/%E4%BD%A0%E5%A5%BD.json.zlib")
            self.assertEqual(replacements[0][-1], "zlib")
            self.assertEqual(replacements[1][-1], "raw")
            self.assertEqual(replacements[0][4], str(len(compressed_blob)))
            self.assertEqual(replacements[0][5], _sha256(compressed_blob))
            self.assertEqual(replacements[0][6], str(len(compressed)))
            self.assertEqual(replacements[0][7], _sha256(compressed))
            self.assertEqual(replacements[1][3], "localization/payload/common/plain.bin.raw")
            self.assertEqual(replacements[1][4], str(len(raw_blob)))
            self.assertEqual(replacements[1][5], _sha256(raw_blob))
            self.assertEqual(replacements[1][6], str(len(raw)))
            self.assertEqual(replacements[1][7], _sha256(raw))

    def test_reuses_per_member_payload_cache_and_only_misses_changed_member(self) -> None:
        from packages.packager import build_obb_install_payload

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, localized, supported = self._fixture(root)
            (localized / "common" / "folder").mkdir(parents=True)
            compressed = localized / "common" / "folder" / "你好.json"
            raw = localized / "common" / "plain.bin"
            compressed.write_bytes(b"first compressed" * 20)
            raw.write_bytes(b"stable raw")
            cache_root = original / "SorceryFontHook" / ".generated" / "cache" / "localization-toolchain"
            real_compress = zlib.compress

            with self._identity_patch(original, supported), patch.object(
                build_obb_install_payload.zlib, "compress", wraps=real_compress
            ) as compress:
                first = build_obb_install_payload.build_payload(
                    original, localized, root / "first", cache_root=cache_root
                )
                second = build_obb_install_payload.build_payload(
                    original, localized, root / "second", cache_root=cache_root
                )
                compressed.write_bytes(b"second compressed" * 20)
                third = build_obb_install_payload.build_payload(
                    original, localized, root / "third", cache_root=cache_root
                )

            self.assertEqual(first["cache"], {"hits": 0, "misses": 2, "schema": "obb-payload-v1"})
            self.assertEqual(second["cache"], {"hits": 2, "misses": 0, "schema": "obb-payload-v1"})
            self.assertEqual(third["cache"], {"hits": 1, "misses": 1, "schema": "obb-payload-v1"})
            self.assertEqual(compress.call_count, 2)

    def test_member_cache_survives_unrelated_obb_content_update(self) -> None:
        from packages.packager import build_obb_install_payload

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, localized, _ = self._fixture(root)
            (localized / "common" / "folder").mkdir(parents=True)
            (localized / "common" / "folder" / "你好.json").write_bytes(
                b"stable localized content" * 20
            )
            cache_root = root / "cache"
            updated_obb = [
                ("folder/你好.json", b"original compressed" * 16, True),
                ("plain.bin", b"updated unrelated bytes", False),
            ]
            real_compress = zlib.compress

            with patch.object(
                build_obb_install_payload.zlib, "compress", wraps=real_compress
            ) as compress:
                first = build_obb_install_payload.build_payload(
                    original, localized, root / "first", cache_root=cache_root
                )
                _write_obb(original / "common.obb", updated_obb)
                second = build_obb_install_payload.build_payload(
                    original, localized, root / "second", cache_root=cache_root
                )

            self.assertEqual(first["cache"]["misses"], 1)
            self.assertEqual(second["cache"]["hits"], 1)
            self.assertEqual(compress.call_count, 2)

    def test_project_cache_root_uses_generated_directory(self) -> None:
        from packages.packager import build_obb_install_payload

        with tempfile.TemporaryDirectory() as temp_dir:
            project = Path(temp_dir) / "SorceryFontHook"
            localized = project / ".generated" / "localization" / "locale"
            localized.mkdir(parents=True)
            config = project / "config"
            config.mkdir()
            (config / "localization-build.toml").write_text("", encoding="utf-8")

            self.assertEqual(
                build_obb_install_payload._project_cache_root(localized),
                project / ".generated" / "cache" / "localization-toolchain",
            )

    def test_rejects_obb_mutation_after_identity_check_before_publish(self) -> None:
        from packages.packager import build_obb_install_payload

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, localized, supported = self._fixture(root)
            (localized / "common").mkdir()
            (localized / "common" / "plain.bin").write_bytes(b"replacement")
            common = original / "common.obb"
            verify_staged_file_set = build_obb_install_payload._verify_staged_file_set

            def mutate_after_staging(staged: Path, expected: dict[str, int]) -> None:
                verify_staged_file_set(staged, expected)
                mutated = bytearray(common.read_bytes())
                mutated[16] ^= 1
                common.write_bytes(mutated)

            with self._identity_patch(original, supported), patch(
                "packages.packager.build_obb_install_payload._verify_staged_file_set",
                side_effect=mutate_after_staging,
            ):
                with self.assertRaisesRegex(ValueError, "common.obb.*changed"):
                    build_obb_install_payload.build_payload(
                        original, localized, root / "mutated-output"
                    )
            self.assertFalse((root / "mutated-output").exists())

    def test_rejects_output_ancestor_or_descendant_of_either_input(self) -> None:
        from packages.packager.build_obb_install_payload import build_payload

        for relation in ("original-child", "localized-child", "shared-parent"):
            with self.subTest(relation=relation), tempfile.TemporaryDirectory() as temp_dir:
                root = Path(temp_dir)
                original, localized, supported = self._fixture(root)
                if relation == "original-child":
                    output = original / "package"
                elif relation == "localized-child":
                    output = localized / "package"
                else:
                    output = root
                with self._identity_patch(original, supported):
                    with self.assertRaisesRegex(ValueError, "overlaps an input root"):
                        build_payload(original, localized, output)

    def test_rejects_junction_at_localized_root_or_below_it(self) -> None:
        from packages.packager.build_obb_install_payload import build_payload

        for relation in ("root", "child"):
            with self.subTest(relation=relation), tempfile.TemporaryDirectory() as temp_dir:
                root = Path(temp_dir)
                original, localized, supported = self._fixture(root)
                target = root / "junction-target"
                target.mkdir()
                if relation == "root":
                    localized.rmdir()
                    (target / "common").mkdir()
                    (target / "common" / "plain.bin").write_bytes(b"replacement")
                    junction = localized
                else:
                    (target / "plain.bin").write_bytes(b"replacement")
                    junction = localized / "common"
                remove_link = self._make_directory_link(junction, target)
                try:
                    with self._identity_patch(original, supported):
                        with self.assertRaisesRegex(ValueError, "reparse point"):
                            build_payload(original, localized, root / "junction-output")
                finally:
                    remove_link()

    def test_rejects_junction_at_original_root(self) -> None:
        from packages.packager.build_obb_install_payload import build_payload

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, localized, supported = self._fixture(root)
            (localized / "common").mkdir()
            (localized / "common" / "plain.bin").write_bytes(b"replacement")
            junction = root / "game-link"
            remove_link = self._make_directory_link(junction, original)
            try:
                with self._identity_patch(original, supported):
                    with self.assertRaisesRegex(ValueError, "reparse point"):
                        build_payload(junction, localized, root / "junction-output")
            finally:
                remove_link()

    def test_rejects_junction_in_output_parent_chain(self) -> None:
        from packages.packager.build_obb_install_payload import build_payload

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, localized, supported = self._fixture(root)
            (localized / "common").mkdir()
            (localized / "common" / "plain.bin").write_bytes(b"replacement")
            target = root / "output-target"
            target.mkdir()
            junction = root / "output-link"
            remove_link = self._make_directory_link(junction, target)
            try:
                with self._identity_patch(original, supported):
                    with self.assertRaisesRegex(ValueError, "reparse point"):
                        build_payload(original, localized, junction / "package")
            finally:
                remove_link()

    def test_read_obb_index_from_verified_bytes_preserves_policy_metadata(self) -> None:
        from packages.packager.apply import read_obb_index_bytes

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, _, _ = self._fixture(root)

            entries = read_obb_index_bytes((original / "common.obb").read_bytes())

            by_name = {entry.name: entry for entry in entries}
            self.assertTrue(by_name["folder/\u4f60\u597d.json"].compressed)
            self.assertFalse(by_name["plain.bin"].compressed)
            self.assertGreater(by_name["folder/\u4f60\u597d.json"].original_size, 0)

    def test_records_new_game_and_obb_identities_in_manifest(self) -> None:
        from packages.packager.build_obb_install_payload import build_payload

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, localized, supported = self._fixture(root)
            (localized / "common").mkdir()
            (localized / "common" / "plain.bin").write_bytes(b"replacement")

            (original / "Sorcery!.exe").write_bytes(b"updated executable")
            _write_obb(
                original / "common.obb",
                [
                    ("folder/你好.json", b"different compressed source" * 8, True),
                    ("plain.bin", b"different raw source", False),
                ],
            )
            report = build_payload(original, localized, root / "new-build")

            self.assertEqual(report["status"], "verified")
            manifest = (root / "new-build" / "localization" / "install.manifest").read_text(
                encoding="ascii"
            )
            game = (original / "Sorcery!.exe").read_bytes()
            common = (original / "common.obb").read_bytes()
            self.assertIn(f"game\tSorcery!.exe\t{len(game)}\t{_sha256(game)}", manifest)
            self.assertIn(f"obb\tcommon.obb\t{len(common)}\t{_sha256(common)}", manifest)
            self.assertNotEqual(_sha256(common), supported["common.obb"][1])

    def test_rejects_missing_executable_and_invalid_or_missing_obbs(self) -> None:
        from packages.packager.build_obb_install_payload import build_payload

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, localized, _ = self._fixture(root)
            (localized / "common").mkdir()
            (localized / "common" / "plain.bin").write_bytes(b"replacement")

            (original / "Sorcery!.exe").unlink()
            with self.assertRaisesRegex(ValueError, r"missing.*Sorcery!\.exe"):
                build_payload(original, localized, root / "missing-game")

            (original / "Sorcery!.exe").write_bytes(b"game executable")
            (original / "common.obb").write_bytes(b"not an AP_Pack archive")
            with self.assertRaisesRegex(ValueError, "invalid OBB signature"):
                build_payload(original, localized, root / "bad-obb")

            (original / "common.obb").unlink()
            with self.assertRaisesRegex(ValueError, "missing.*common.obb"):
                build_payload(original, localized, root / "missing-obb")

    def test_rejects_invalid_compression_for_a_target_entry(self) -> None:
        from packages.packager.build_obb_install_payload import build_payload

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, localized, _ = self._fixture(root)
            (localized / "common" / "folder").mkdir(parents=True)
            (localized / "common" / "folder" / "你好.json").write_bytes(b"replacement")
            common = original / "common.obb"
            damaged = bytearray(common.read_bytes())
            damaged[16] ^= 0xFF
            common.write_bytes(damaged)

            with self.assertRaisesRegex(ValueError, "target entry.*invalid zlib"):
                build_payload(original, localized, root / "bad-compression")

    def test_rejects_missing_duplicate_and_case_colliding_entries_without_publish(self) -> None:
        from packages.packager.build_obb_install_payload import build_payload

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            duplicate_entries = [("duplicate.json", b"one", False), ("duplicate.json", b"two", False)]
            original, localized, supported = self._fixture(root, duplicate_entries)
            (localized / "common").mkdir()
            (localized / "common" / "duplicate.json").write_bytes(b"replacement")
            with self._identity_patch(original, supported):
                with self.assertRaisesRegex(ValueError, "duplicate OBB entry"):
                    build_payload(original, localized, root / "duplicate-output")
            self.assertFalse((root / "duplicate-output").exists())

            other_root = root / "other"
            other_root.mkdir()
            original, localized, supported = self._fixture(
                other_root,
                [("Stra\u00dfe.json", b"one", False), ("STRASSE.json", b"two", False)],
            )
            (localized / "common").mkdir()
            (localized / "common" / "Stra\u00dfe.json").write_bytes(b"replacement one")
            (localized / "common" / "STRASSE.json").write_bytes(b"replacement two")
            with self._identity_patch(original, supported):
                with self.assertRaisesRegex(ValueError, "case-colliding"):
                    build_payload(original, localized, other_root / "collision-output")

            missing_root = root / "missing"
            missing_root.mkdir()
            original, localized, supported = self._fixture(missing_root)
            (localized / "common").mkdir()
            (localized / "common" / "not-in-archive.json").write_bytes(b"replacement")
            with self._identity_patch(original, supported):
                with self.assertRaisesRegex(ValueError, "not in common.obb"):
                    build_payload(original, localized, missing_root / "missing-output")

    def test_derives_an_unlisted_container_from_the_localized_member(self) -> None:
        from packages.packager.build_obb_install_payload import build_payload

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, localized, _ = self._fixture(root)
            _write_obb(original / "future.obb", [("new.json", b"original", False)])
            (localized / "future").mkdir()
            (localized / "future" / "new.json").write_bytes(b"replacement")

            report = build_payload(original, localized, root / "future-output")

            self.assertEqual(report["containers"], 1)
            manifest = (
                root / "future-output" / "localization" / "install.manifest"
            ).read_text(encoding="ascii")
            obb_lines = [line for line in manifest.splitlines() if line.startswith("obb\t")]
            self.assertEqual(len(obb_lines), 1)
            self.assertTrue(obb_lines[0].startswith("obb\tfuture.obb\t"))

    def test_game_metadata_builds_byte_identical_payload_without_obbs(self) -> None:
        import json
        from packages.packager.build_obb_install_payload import (
            build_payload,
            export_game_metadata,
        )

        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            original, localized, _ = self._fixture(root)
            _write_obb(original / "common.obb", [("spellBook.json", b"original-spell", True)])
            _write_obb(original / "s1.obb", [("credits.html", b"<p>hi</p>", False)])
            (localized / "common").mkdir()
            (localized / "common" / "spellBook.json").write_bytes(b"{\"zh\":1}")
            (localized / "s1").mkdir()
            (localized / "s1" / "credits.html").write_bytes(b"<p>zh</p>")

            direct_out = root / "direct"
            direct = build_payload(original, localized, direct_out, no_cache=True)

            meta_path = root / "game-metadata.json"
            meta = export_game_metadata(original, ("common/spellBook.json", "s1/credits.html"))
            meta_path.write_text(json.dumps(meta, indent=2), encoding="utf-8")

            meta_out = root / "from-metadata"
            from_meta = build_payload(None, localized, meta_out, no_cache=True, game_metadata=meta_path)

            self.assertEqual(from_meta["manifest_sha256"], direct["manifest_sha256"])
            self.assertEqual(
                (meta_out / "localization" / "install.manifest").read_bytes(),
                (direct_out / "localization" / "install.manifest").read_bytes(),
            )
            self.assertEqual(
                (meta_out / "localization" / "payload" / "common" / "spellBook.json.zlib").read_bytes(),
                (direct_out / "localization" / "payload" / "common" / "spellBook.json.zlib").read_bytes(),
            )
            self.assertEqual(
                (meta_out / "localization" / "payload" / "s1" / "credits.html.raw").read_bytes(),
                (direct_out / "localization" / "payload" / "s1" / "credits.html.raw").read_bytes(),
            )

    def test_script_entrypoint_loads_when_run_by_path(self) -> None:
        repository = Path(__file__).resolve().parents[1]
        result = subprocess.run(
            [sys.executable, "packages/packager/build_obb_install_payload.py", "--help"],
            cwd=repository,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            check=False,
        )

        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("original_root", result.stdout)
        self.assertIn("--no-cache", result.stdout)


if __name__ == "__main__":
    unittest.main()
