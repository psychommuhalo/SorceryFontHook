"""Build and verify native player files and assemble the release archives."""

from __future__ import annotations

from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from urllib.parse import unquote
from zipfile import BadZipFile, ZipFile

from packages.packager import build_obb_install_payload, release_lock
from packages.packager.build_contracts import _sha256_file, canonical_json_bytes, safe_relative
from packages.packager.incremental_tasks import LocalizationIdentity


PLAYER_ARCHIVE = "SorceryFontHook.zip"
UPDATE_ARCHIVE = "SorceryFontHook-LocaleUpdate.zip"
LOCALE_FEED = "locale-update.json"
_LOCALE_ARCHIVE_BASE = "https://github.com/psychommuhalo/SorceryFontHook/releases/download/locale-latest"
BITMAP_ARCHIVE = "SorceryFontHook-BitmapFonts.zip"
FONT_KIT_ARCHIVE = "SorceryFontHook-FontModKit.zip"
ATTESTATION = "SorceryFontHook.attestation.json"
PLAYER_DIR = "SorceryFontHook"
INSTALLER = "Install SorceryFontHook.exe"
UNINSTALLER = "Uninstall SorceryFontHook.exe"
LOCALIZATION_FILES = ("locale.sfhpak",)
_LEGACY_LOCALIZATION_FILES = ("install.manifest", "runtime-layouts.json", "font-coverage.txt")
_INSTALL_MANIFEST = "localization/install.manifest"
_LOCALE_PAK = "localization/locale.sfhpak"
_VECTOR_FONT_ROOT = "mods/fonts/vector/"
_VECTOR_FONT_INDEX = _VECTOR_FONT_ROOT + "font-profiles.json"
_FONT_EXTENSIONS = {".ttf", ".otf", ".ttc", ".otc"}
CI_FILES = ("SHA256SUMS.txt", release_lock.LOCK_FILE_NAME)
_NATIVE_FILES = {
    "SorceryFontHook.dll": {"kernel32.dll", "api-ms-win-core-synch-l1-2-0.dll"},
    "SorceryFontHookLauncher.exe": {
        "bcrypt.dll", "user32.dll", "d2d1.dll", "dwrite.dll",
        "dwmapi.dll", "ole32.dll", "shell32.dll", "gdi32.dll", "kernel32.dll",
    },
    "SorceryFontHookUninstaller.exe": {"user32.dll", "kernel32.dll"},
}
_FORBIDDEN_EXTENSIONS = {".obb", ".pdb", ".lib", ".exp", ".ilk", ".py", ".ps1", *_FONT_EXTENSIONS}


def _visual_studio_tool(name: str, pattern: str) -> str:
    executable = shutil.which(name)
    if executable:
        return executable
    vswhere = Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)")) / (
        "Microsoft Visual Studio/Installer/vswhere.exe"
    )
    if vswhere.is_file():
        output = subprocess.check_output(
            [vswhere, "-all", "-prerelease", "-products", "*", "-property", "installationPath"],
            text=True, errors="replace",
        )
        for installation in output.splitlines():
            for candidate in sorted(Path(installation).glob(pattern), reverse=True):
                if candidate.is_file():
                    return str(candidate)
    raise ValueError(f"Visual Studio tool not found: {name}")


def _verify_native(image: Path, dumpbin: str, allowed: set[str]) -> None:
    headers = subprocess.check_output(
        [dumpbin, "/nologo", "/headers", str(image)], text=True, errors="replace"
    )
    image_kind = "DLL" if image.suffix == ".dll" else "EXECUTABLE IMAGE"
    if not (
        re.search(rf"^\s*File Type: {image_kind}\s*$", headers, re.M | re.I)
        and re.search(r"^\s*14C machine \(x86\)\s*$", headers, re.M | re.I)
        and re.search(r"^\s*10B magic # \(PE32\)\s*$", headers, re.M | re.I)
    ):
        raise ValueError(f"expected x86 PE32 {image_kind}: {image}")
    imports = subprocess.check_output(
        [dumpbin, "/nologo", "/dependents", str(image)], text=True, errors="replace"
    )
    actual = {name.casefold() for name in re.findall(r"^\s*([\w.-]+\.dll)\s*$", imports, re.M | re.I)}
    if actual != allowed:
        raise ValueError(f"unexpected dependencies in {image.name}: {sorted(actual ^ allowed)}")


def build_native(root: Path, game_root: Path) -> Path:
    msbuild = _visual_studio_tool("MSBuild.exe", "MSBuild/Current/Bin/MSBuild.exe")
    dumpbin = _visual_studio_tool("dumpbin.exe", "VC/Tools/MSVC/*/bin/Hostx*/x86/dumpbin.exe")
    output = root / ".generated/release-native/Win32/Release"
    subprocess.run(
        [msbuild, str(root / "SorceryFontHook.sln"), "/t:Build",
         "/p:Configuration=Release", "/p:Platform=Win32", f"/p:OutDir={output}{os.sep}",
         "/m", "/nologo", "/v:minimal"],
        cwd=root, check=True, stdout=sys.stderr,
    )
    subprocess.run(
        [output / "SorceryFontHookTests.exe"], cwd=root, check=True, stdout=sys.stderr,
        env={**os.environ, "SORCERY_GAME_DIR": str(game_root)},
    )
    for name, allowed in _NATIVE_FILES.items():
        _verify_native(output / name, dumpbin, allowed)
    return output


def _copy_files(target: Path, files: dict[str, Path]) -> None:
    for relative, source in files.items():
        destination = target / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, destination)


def _verify_zip(archive: Path, expected: set[str], *, vector_fonts: set[str] | None = None) -> None:
    try:
        with ZipFile(archive) as package:
            names = package.namelist()
    except BadZipFile as error:
        raise ValueError(f"invalid release ZIP: {archive}") from error
    if len(names) != len(expected) or set(names) != expected:
        raise ValueError(f"unexpected ZIP members in {archive.name}: {sorted(set(names) ^ expected)}")
    for name in names:
        path = safe_relative(name, "ZIP member")
        allowed_vector = (vector_fonts is not None and name in vector_fonts
                          and path.suffix.casefold() in _FONT_EXTENSIONS)
        if path.as_posix() != name or (path.suffix.casefold() in _FORBIDDEN_EXTENSIONS and not allowed_vector):
            raise ValueError(f"forbidden ZIP member in {archive.name}: {name}")


def _localization_members(root: Path) -> tuple[str, ...]:
    payload = []
    for line in (root / "install.manifest").read_text(encoding="ascii").splitlines():
        fields = line.split("\t")
        if fields[0] == "replace":
            path = safe_relative(unquote(fields[3]), "install manifest payload")
            payload.append(path.relative_to("localization/payload").as_posix())
    if not payload:
        raise ValueError("install manifest has no payload entries")
    optional = ("ui-strings.json",) if (root / "ui-strings.json").is_file() else ()
    return tuple(f"localization/{name}" for name in (
        *_LEGACY_LOCALIZATION_FILES, *optional, *(f"payload/{name}" for name in payload),
    ))


def _font_files(font_output: Path, font_names: tuple[str, ...], *, distance: bool) -> dict[str, Path]:
    folder = "mods/fonts/distance" if distance else "mods/fonts"
    source = font_output / "distance" if distance else font_output
    return {
        f"{folder}/{name}{extension}": source / f"{name}{extension}"
        for name in font_names for extension in (".font", ".ktx")
    }


def _validate_vector_font_members(files: dict[str, Path]) -> None:
    if _VECTOR_FONT_INDEX not in files or len(files) < 2:
        raise ValueError("vector font build did not produce a profile index and fonts")
    names = set()
    for name in files:
        path = safe_relative(name, "vector font member")
        if (path.as_posix() != name or not name.startswith(_VECTOR_FONT_ROOT)
                or (name != _VECTOR_FONT_INDEX and path.suffix.casefold() not in _FONT_EXTENSIONS)
                or any(":" in part for part in path.parts) or name.casefold() in names):
            raise ValueError(f"invalid vector font member: {name}")
        names.add(name.casefold())


def _build_locale_pak(members: dict[str, bytes], runtime: dict, metadata: dict[str, bytes]) -> bytes:
    from packages.packager.locale_pak import build_locale_pak
    from packages.packager.rlb_compiler import compile_rlb

    return build_locale_pak({**members, **metadata, "runtime-layouts.rlb": compile_rlb(runtime)}, all_raw=True)


def _release_overlay(game_root: Path, output: Path) -> tuple[dict[str, bytes], dict[str, object]]:
    records = build_obb_install_payload._localized_files(output / "locale/zh")
    members = {f"{container}/{name}": path.read_bytes() for container, name, path in records}
    context = build_obb_install_payload.prepare_payload(game_root, tuple(members))
    headers = [
        ("schema", build_obb_install_payload.SCHEMA),
        ("release", str(build_obb_install_payload.RELEASE)),
        ("game", "Sorcery!.exe", str(context.game_size), context.game_sha256),
        ("zlib", "zlib1.dll", str(context.zlib_size), context.zlib_sha256),
        *[("obb", name, str(size), digest) for name, (size, digest) in sorted(context.obbs.items())],
    ]
    # The overlay installer validates original game identities from this manifest.
    manifest = "".join("\t".join(row) + "\r\n" for row in headers).encode("ascii")
    archive = _build_locale_pak(members, json.loads((output / "runtime-layouts.json").read_bytes()), {
        "font-coverage.txt": (output / "characters.txt").read_bytes(),
        "ui-strings.json": (output / "ui-strings.json").read_bytes(),
    })
    build_obb_install_payload.verify_payload_source(context)
    return {_INSTALL_MANIFEST: manifest, _LOCALE_PAK: archive}, {
        "status": "verified",
        "format": "SFHPAK01",
        "release": build_obb_install_payload.RELEASE,
        "containers": len(context.obbs),
        "replacements": len(members),
        "manifest_sha256": build_obb_install_payload._sha256_bytes(manifest),
    }


def _write_player(
    root: Path, staged: Path, player: Path, localization: dict[str, bytes], native: Path,
    vector_fonts: dict[str, Path], distance_fonts: dict[str, Path], *,
    identity: LocalizationIdentity, ci_evidence: bool, textures: tuple[Path, ...] = (),
) -> None:
    _validate_vector_font_members(vector_fonts)
    assets = {
        "SorceryFontHook.dll": native / "SorceryFontHook.dll",
        "defaults/mods/SorceryFontHook.ini": root / "config/SorceryFontHook.release.ini",
        **vector_fonts,
        **distance_fonts,
        **{f"mods/textures/zh/{path.name}": path for path in textures},
    }
    package_root = player / PLAYER_DIR
    _copy_files(package_root, assets)
    (package_root / "localization").mkdir()
    for name in (_INSTALL_MANIFEST, _LOCALE_PAK):
        (package_root / name).write_bytes(localization[name])
    _copy_files(player, {
        INSTALLER: native / "SorceryFontHookLauncher.exe",
        UNINSTALLER: native / "SorceryFontHookUninstaller.exe",
    })
    expected = set(assets) | {_INSTALL_MANIFEST, _LOCALE_PAK}
    if ci_evidence:
        lock = release_lock.build_release_lock(package_root, {}, authoritative_localization=identity)
        sums = package_root / "SHA256SUMS.txt"
        entries = lock["package"]["files"]
        sums.write_text("".join(
            f"{entry['sha256']}  {entry['path']}\n" for entry in entries
        ), encoding="utf-8", newline="\n")
        entries.append({"path": sums.name, "sha256": _sha256_file(sums), "size": sums.stat().st_size})
        entries.sort(key=lambda entry: entry["path"])
        release_lock.write_canonical_json(package_root / CI_FILES[1], lock)
        expected.update(CI_FILES)
    archive = staged / PLAYER_ARCHIVE
    paths = {INSTALLER, UNINSTALLER, *(f"{PLAYER_DIR}/{name}" for name in expected)}
    release_lock.write_locale_zip({name: (player / name).read_bytes() for name in paths}, archive)
    _verify_zip(archive, paths, vector_fonts={f"{PLAYER_DIR}/{name}" for name in vector_fonts})
    if ci_evidence:
        release_lock.build_external_attestation(
            archive, package_root / release_lock.LOCK_FILE_NAME, staged / ATTESTATION
        )
    package_root.replace(staged / PLAYER_DIR)


def _publication_time() -> datetime:
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    return datetime.fromtimestamp(int(epoch), timezone.utc) if epoch else datetime.now(timezone.utc)


def _write_locale_update(staged: Path, files: dict[str, bytes], version: str,
                         textures: tuple[Path, ...] = (), *, paratranz_meta: dict | None = None,
                         generated: datetime | None = None) -> None:
    files = {**files, **{f"localization/textures/{path.name}": path.read_bytes() for path in textures}}
    paths = sorted(files)
    manifest = {
        "version": version,
        "generated_at": (generated or _publication_time()).isoformat(timespec="seconds"),
        "file_count": len(paths),
        "paths": paths,
    }
    if paratranz_meta is not None:
        for key in ("paratranz_fingerprint", "paratranz_updated_at"):
            manifest[key] = paratranz_meta[key]
    files["update.manifest.json"] = canonical_json_bytes(manifest)
    archive = staged / UPDATE_ARCHIVE
    release_lock.write_locale_zip(files, archive)
    _verify_zip(archive, set(files))


def _locale_textures(root: Path) -> tuple[Path, ...]:
    return tuple(sorted(path for path in (root / "mods/textures/zh").glob("*")
                        if path.is_file() and path.suffix in {".png", ".ktx"}))


def _stage_install_payload(game_root: Path | None, localization_output: Path, payload: Path, *,
                           no_cache: bool, game_metadata: Path | None = None) -> dict[str, object]:
    report = build_obb_install_payload.build_payload(
        game_root, localization_output / "locale/zh", payload,
        no_cache=no_cache, game_metadata=game_metadata,
    )
    _copy_files(payload / "localization", {
        "runtime-layouts.json": localization_output / "runtime-layouts.json",
        "font-coverage.txt": localization_output / "characters.txt",
        "ui-strings.json": localization_output / "ui-strings.json",
    })
    return report


def stage_locale_update(
    root: Path, game_root: Path | None, staged: Path, localization_output: Path, *,
    version: str | None, no_cache: bool = False, paratranz_meta: dict | None = None,
    archive_base_url: str | None = None, game_metadata: Path | None = None,
) -> dict[str, object]:
    """Stage the standalone localization ZIP and its rolling-release feed."""
    generated = _publication_time()
    published_at = generated.isoformat(timespec="seconds").replace("+00:00", "Z")
    version = version or generated.strftime("locale-%Y%m%d-%H%M")
    # The payload builder guards its original game tree against output overlap.
    with tempfile.TemporaryDirectory(prefix="sfh-release-payload-") as temporary:
        work = Path(temporary)
        payload = work / "payload"
        report = _stage_install_payload(
            game_root, localization_output, payload,
            no_cache=no_cache, game_metadata=game_metadata,
        )
        localization = payload / "localization"
        files = {name: (payload / name).read_bytes() for name in _localization_members(localization)}
        _write_locale_update(staged, files, version,
                             _locale_textures(root), paratranz_meta=paratranz_meta, generated=generated)
    archive = staged / UPDATE_ARCHIVE
    digest = _sha256_file(archive)
    meta = paratranz_meta or {}
    feed = {
        "schema": "sorcery-locale-update-feed/v1",
        "version": version,
        "published_at": published_at,
        "paratranz_project_id": meta.get("paratranz_project_id"),
        "paratranz_fingerprint": meta.get("paratranz_fingerprint"),
        "paratranz_updated_at": meta.get("paratranz_updated_at"),
        "progress": meta.get("progress"),
        "archive": {
            "filename": UPDATE_ARCHIVE,
            "url": f"{(archive_base_url or _LOCALE_ARCHIVE_BASE).rstrip('/')}/{UPDATE_ARCHIVE}",
            "size": archive.stat().st_size,
            "sha256": digest.upper(),
        },
        "notes": "ParaTranz 自动同步更新" if paratranz_meta else "本地译文构建",
    }
    release_lock.write_canonical_json(staged / LOCALE_FEED, feed)
    return report


def _write_font_kit(
    root: Path, kit: Path, archive: Path, profiles: tuple, characters: Path,
) -> None:
    from packages.packager.font_converter.converter import _input_paths
    from packages.packager.font_converter.profile_config import INI_NAME

    _copy_files(kit, {
        path.relative_to(root).as_posix(): path
        for profile in profiles for path in (*_input_paths(profile), profile.directory / INI_NAME)
        if path.name != "characters.txt"
    })
    shared = root / "config/font-shared"
    _copy_files(kit, {
        path.relative_to(root).as_posix(): path for path in shared.iterdir() if path.is_file()
    })
    _copy_files(kit, {
        f"{profile.directory.relative_to(root).as_posix()}/characters.txt": characters
        for profile in profiles
    })
    _copy_files(kit, {
        name: root / name for name in ("packages/packager/__init__.py", "packages/packager/font_converter.py", "requirements-font-converter.txt")
    })
    shutil.copytree(root / "packages/packager/font_converter", kit / "packages/packager/font_converter", ignore=shutil.ignore_patterns("__pycache__"))
    release_lock.write_deterministic_zip(kit, archive)


def stage_release(
    root: Path, game_root: Path, staged: Path, localization_output: Path, font_output: Path,
    profile_root: Path, release_profiles: tuple[str, ...], identity: LocalizationIdentity, *,
    vector_fonts: dict[str, Path], emit_distance_fonts: bool = False,
    ci_evidence: bool = False, emit_bitmap_pack: bool = False, emit_font_kit: bool = False,
) -> dict[str, object]:
    from packages.packager.font_converter.profile_config import _load_profile

    native = build_native(root, game_root)
    profiles = tuple(_load_profile(profile_root / name) for name in release_profiles) if (
        emit_distance_fonts or emit_bitmap_pack or emit_font_kit
    ) else ()
    font_names = tuple(profile.output_name for profile in profiles)
    distance_fonts = _font_files(font_output, font_names, distance=True) if emit_distance_fonts else {}
    characters = localization_output / "characters.txt"
    textures = _locale_textures(root)
    localization, report = _release_overlay(game_root, localization_output)
    with tempfile.TemporaryDirectory(prefix=".release-", dir=staged) as workspace:
        work = Path(workspace)
        _write_player(root, staged, work / "player", localization, native, vector_fonts,
                      distance_fonts, identity=identity, ci_evidence=ci_evidence, textures=textures)
        version = os.environ.get("GITHUB_REF_NAME") or subprocess.check_output(
            ["git", "describe", "--tags", "--always"], cwd=root, text=True
        ).strip()
        _write_locale_update(staged, {_LOCALE_PAK: localization[_LOCALE_PAK]}, version, textures)
        if emit_bitmap_pack:
            bitmap = work / "bitmap"
            files = {f"{PLAYER_DIR}/{name}": path for name, path in
                     _font_files(font_output, font_names, distance=False).items()}
            _copy_files(bitmap, files)
            release_lock.write_deterministic_zip(bitmap, staged / BITMAP_ARCHIVE)
            _verify_zip(staged / BITMAP_ARCHIVE, set(files))
        if emit_font_kit:
            _write_font_kit(root, work / "kit", staged / FONT_KIT_ARCHIVE, profiles, characters)
    return report
