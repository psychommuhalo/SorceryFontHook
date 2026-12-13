from __future__ import annotations

import hashlib
import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from packages.packager.apply import pack_obb, read_obb_index, read_obb_index_bytes
from packages.packager.build_obb_install_payload import (
    _localized_files,
    export_game_metadata,
    prepare_payload,
    prepare_payload_from_metadata,
    verify_payload_source,
)
from packages.packager.locale_pak import read_locale_pak
from packages.packager.release_verify import _release_overlay


class ObbInstallPayloadTests(unittest.TestCase):
    def setUp(self) -> None:
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.game = root / "game"
        self.game.mkdir()
        (self.game / "Sorcery!.exe").write_bytes(b"fixture game executable")
        (self.game / "zlib1.dll").write_bytes(b"fixture zlib")
        source = root / "original"
        source.mkdir()
        (source / "dialogue.json").write_text(json.dumps({"text": "original" * 32}), encoding="utf-8")
        (source / "plain.bin").write_bytes(b"original raw")
        self.obb = self.game / "common.obb"
        pack_obb(source, {"extracted_files": [
            {"name": "dialogue.json", "original_name": "folder/dialogue.json", "is_compressed": True},
            {"name": "plain.bin", "original_name": "plain.bin", "is_compressed": False},
            {"name": "plain.bin", "original_name": "你好.bin", "is_compressed": False},
        ]}, self.obb)
        self.members = ("common/folder/dialogue.json", "common/plain.bin")
        self.output = root / "output"
        self.localized = self.output / "locale/zh"
        for member in self.members:
            path = self.localized / member
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(f"译文 {member}".encode())

    def test_overlay_manifest_records_original_identities_and_packs_localized_bytes(self) -> None:
        (self.output / "runtime-layouts.json").write_text(json.dumps({
            "schema_version": 3, "registry_sha256": "a" * 64, "layouts": [],
        }), encoding="utf-8")
        (self.output / "characters.txt").write_text("译文", encoding="utf-8")
        (self.output / "ui-strings.json").write_bytes(b"{}")

        overlay, report = _release_overlay(self.game, self.output)

        self.assertEqual(set(overlay), {"localization/install.manifest", "localization/locale.sfhpak"})
        manifest = overlay["localization/install.manifest"]
        expected = ["schema\tsorcery-font-hook-obb-install/v1", "release\t1"]
        for kind, name in (("game", "Sorcery!.exe"), ("zlib", "zlib1.dll"), ("obb", "common.obb")):
            data = (self.game / name).read_bytes()
            digest = hashlib.sha256(data).hexdigest().upper()
            expected.append(f"{kind}\t{name}\t{len(data)}\t{digest}")
        self.assertEqual(manifest, ("\r\n".join(expected) + "\r\n").encode("ascii"))
        self.assertEqual(report["manifest_sha256"], hashlib.sha256(manifest).hexdigest().upper())
        self.assertEqual((report["status"], report["format"], report["containers"], report["replacements"]),
                         ("verified", "SFHPAK01", 1, 2))
        members = read_locale_pak(overlay["localization/locale.sfhpak"])
        self.assertEqual(set(members), {*self.members, "runtime-layouts.rlb", "font-coverage.txt", "ui-strings.json"})
        for member in self.members:
            self.assertEqual(members[member], (self.localized / member).read_bytes())

    def test_metadata_round_trip_preserves_verified_members_without_originals(self) -> None:
        direct = prepare_payload(self.game, self.members)
        metadata = export_game_metadata(self.game, self.members)
        path = self.output / "game-metadata.json"
        path.write_text(json.dumps(metadata), encoding="utf-8")
        self.obb.unlink()

        cloud = prepare_payload_from_metadata(path, tuple(reversed(self.members)))
        self.assertEqual(cloud.members, direct.members)
        self.assertEqual(cloud.obbs, direct.obbs)
        self.assertEqual((cloud.game_size, cloud.game_sha256, cloud.zlib_size, cloud.zlib_sha256),
                         (direct.game_size, direct.game_sha256, direct.zlib_size, direct.zlib_sha256))
        live_entries = direct.entries["common"]
        self.assertEqual(set(cloud.entries["common"]), {"folder/dialogue.json", "plain.bin"})
        for name, remote in cloud.entries["common"].items():
            entry = live_entries[name]
            self.assertEqual((remote.original_size, remote.packed_size, remote.compressed),
                             (entry.original_size, entry.packed_size, entry.compressed))
        with self.assertRaisesRegex(ValueError, "not in common.obb metadata"):
            prepare_payload_from_metadata(path, ("common/missing.json",))
        metadata["obbs"]["common.obb"]["entries"]["plain.bin"]["original_size"] = True
        path.write_text(json.dumps(metadata), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "game metadata sizes invalid"):
            prepare_payload_from_metadata(path, self.members)

    def test_file_and_byte_index_readers_preserve_compression_metadata(self) -> None:
        entries = read_obb_index(self.obb)
        self.assertEqual(read_obb_index_bytes(self.obb.read_bytes()), entries)
        policies = {entry.name: entry.compressed for entry in entries}
        self.assertEqual(policies, {"folder/dialogue.json": True, "plain.bin": False, "你好.bin": False})

    def test_rejects_live_source_mutation_after_preparation(self) -> None:
        context = prepare_payload(self.game, self.members)
        with self.obb.open("ab") as stream:
            stream.write(b"x")
        with self.assertRaisesRegex(ValueError, r"common\.obb changed after validation"):
            verify_payload_source(context)

    def test_rejects_invalid_target_compression(self) -> None:
        target = next(entry for entry in read_obb_index(self.obb) if entry.compressed)
        damaged = bytearray(self.obb.read_bytes())
        damaged[target.data_offset] ^= 0xFF
        self.obb.write_bytes(damaged)
        with self.assertRaisesRegex(ValueError, "target entry.*invalid zlib"):
            prepare_payload(self.game, self.members)

    def test_rejects_trailing_bytes_in_target_compression_frame(self) -> None:
        data = bytearray(self.obb.read_bytes())
        table = struct.unpack_from("<I", data, 12)[0]
        for index, entry in enumerate(read_obb_index(self.obb)):
            if entry.compressed:
                struct.pack_into("<I", data, table + 20 * index + 12, entry.packed_size + 1)
                break
        self.obb.write_bytes(data)
        with self.assertRaisesRegex(ValueError, "target entry.*invalid zlib framing"):
            prepare_payload(self.game, self.members)

    def test_rejects_duplicate_archive_entries(self) -> None:
        data = bytearray(self.obb.read_bytes())
        table = struct.unpack_from("<I", data, 12)[0]
        data[table + 20:table + 28] = data[table:table + 8]
        self.obb.write_bytes(data)
        with self.assertRaisesRegex(ValueError, "duplicate OBB entry"):
            prepare_payload(self.game, self.members)

    def test_rejects_missing_target_and_duplicate_member(self) -> None:
        with self.assertRaisesRegex(ValueError, r"localized entry 'absent.json' is not in common\.obb"):
            prepare_payload(self.game, ("common/absent.json",))
        with self.assertRaisesRegex(ValueError, "contain duplicates"):
            prepare_payload(self.game, (self.members[0],) * 2)

    def test_rejects_missing_game_and_missing_or_invalid_archive(self) -> None:
        exe = self.game / "Sorcery!.exe"
        exe.unlink()
        with self.assertRaisesRegex(ValueError, r"missing.*Sorcery!\.exe"):
            prepare_payload(self.game, self.members)
        exe.write_bytes(b"game executable")
        zlib = self.game / "zlib1.dll"
        zlib.unlink()
        with self.assertRaisesRegex(ValueError, r"missing.*zlib1\.dll"):
            prepare_payload(self.game, self.members)
        zlib.write_bytes(b"fixture zlib")
        self.obb.write_bytes(b"not an AP_Pack archive")
        with self.assertRaisesRegex(ValueError, "invalid OBB signature"):
            prepare_payload(self.game, self.members)
        self.obb.unlink()
        with self.assertRaisesRegex(ValueError, r"missing.*common\.obb"):
            prepare_payload(self.game, self.members)

    def test_derives_container_from_localized_member(self) -> None:
        extra = self.game / "future.obb"
        self.obb.rename(extra)
        context = prepare_payload(self.game, ("future/plain.bin",))
        self.assertEqual(set(context.obbs), {"future.obb"})

    def test_rejects_case_colliding_localized_paths(self) -> None:
        for name in ("Straße.json", "STRASSE.json"):
            (self.localized / "common" / name).write_bytes(b"replacement")
        with self.assertRaisesRegex(ValueError, "case-colliding Windows paths"):
            _localized_files(self.localized)

    def test_rejects_reparse_points_in_original_and_localized_roots(self) -> None:
        def link_directory(link: Path, target: Path) -> None:
            if sys.platform == "win32":
                subprocess.run(["cmd", "/d", "/c", "mklink", "/J", str(link), str(target)],
                               capture_output=True, check=True)
                self.addCleanup(link.rmdir)
            else:
                link.symlink_to(target, target_is_directory=True)
                self.addCleanup(link.unlink)

        game_link = self.game.with_name("game-link")
        link_directory(game_link, self.game)
        with self.assertRaisesRegex(ValueError, "original root contains a reparse point"):
            prepare_payload(game_link, self.members)
        locale_link = self.localized.with_name("locale-link")
        link_directory(locale_link, self.localized)
        with self.assertRaisesRegex(ValueError, "localized root contains a reparse point"):
            _localized_files(locale_link)
        child_link = self.localized / "other"
        link_directory(child_link, self.localized / "common")
        with self.assertRaisesRegex(ValueError, "localized resource contains a reparse point"):
            _localized_files(self.localized)


if __name__ == "__main__":
    unittest.main()
