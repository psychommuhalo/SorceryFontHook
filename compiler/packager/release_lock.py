"""Write ZIP archives using the Deflate method supported by the settings app."""

from pathlib import Path
import os
import shutil
import subprocess
from tempfile import TemporaryDirectory

from compiler.packager.build_contracts import safe_relative


def write_locale_zip(files: dict[str, bytes], archive: Path) -> None:
    encoder = shutil.which("7z") or shutil.which("7zz") or shutil.which("7za")
    if not encoder and os.name == "nt":
        installed = Path(os.environ.get("ProgramFiles", "C:/Program Files")) / "7-Zip/7z.exe"
        if installed.is_file():
            encoder = str(installed)
    if not encoder:
        raise FileNotFoundError("7-Zip is required (7z, 7zz, or 7za)")

    archive = archive.resolve()
    with TemporaryDirectory(dir=archive.parent) as temporary:
        work = Path(temporary)
        payload = work / "payload"
        for name, data in files.items():
            relative = safe_relative(name, "ZIP member")
            if relative.as_posix() != name or any(":" in part for part in relative.parts):
                raise ValueError(f"invalid ZIP member: {name!r}")
            path = payload / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        staged = work / "archive.zip"
        subprocess.run(
            [encoder, "a", "-tzip", "-mm=Deflate", "-mx=9", "-mmt=1", "-mtc=off", "-mcu=on",
             "-spd", str(staged), "--", *files],
            cwd=payload, stdout=subprocess.DEVNULL, check=True,
        )
        staged.replace(archive)
