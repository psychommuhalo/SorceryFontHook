"""Export and verify the ten text-bearing UI textures from common.obb."""

import argparse
import json
import struct
import sys
import zlib
from pathlib import Path

from PIL import Image  # Pillow (MIT-CMU), PNG encoding and validation.

from compiler.packager.apply import read_obb_index


TEXTURES = (
    "stamina-flag",
    "secondary-flags",
    "enemy-stamina-flag",
    "flags-flat",
    "combat-drag-instruction",
    "combat-bar-label",
    "settings-credits-button",
    "settings-feedback-button",
    "settings-reset-button",
    "settings-signup-button",
)
DEFAULT_OBB = Path("../common.obb")
DEFAULT_PREVIEW = Path(".generated/m8-deliverables/textures-preview")
DEFAULT_REPLACEMENTS = Path("mods/textures/zh")


def _read_entry(stream, entry):
    stream.seek(entry.data_offset)
    data = stream.read(entry.packed_size)
    if entry.compressed:
        data = zlib.decompress(data)
    if len(data) != entry.original_size:
        raise ValueError(f"{entry.name}: OBB size mismatch")
    return data


def _read_textures(obb):
    entries = {entry.name: entry for entry in read_obb_index(obb)}
    with obb.open("rb") as stream:
        for name in TEXTURES:
            source = f"{name}.ktx"
            img_name = f"{name}.img"
            for filename in (source, img_name):
                if filename not in entries:
                    raise ValueError(f"{obb}: missing {filename}")
            texture = _read_entry(stream, entries[source])
            img = _read_entry(stream, entries[img_name])

            # These .ktx entries use the Crunch crn_packed_int header, not KTX1.
            # Width and height are big-endian, followed by mip count, faces and format.
            if len(texture) < 19 or texture[:2] != b"Hx":
                raise ValueError(f"{source}: expected a Crunch texture")
            width, height, levels, faces, encoding = struct.unpack_from(">HHBBB", texture, 12)
            if not width or not height or not levels or faces != 1 or encoding != 2:
                raise ValueError(f"{source}: expected a single-face DXT5 texture")

            # AP image metadata uses the same five little-endian words as extras_extract.
            if len(img) != 20:
                raise ValueError(f"{img_name}: expected 20 bytes")
            version, logical_w, logical_h, pixel_w, pixel_h = struct.unpack("<5I", img)
            yield texture, img, {
                "texture": source,
                "png": f"{name}.png",
                "img": img_name,
                "img_version": version,
                "canvas_width": width,
                "canvas_height": height,
                "logical_width": logical_w,
                "logical_height": logical_h,
                "pixel_width": pixel_w,
                "pixel_height": pixel_h,
            }


def export_textures(obb: Path, output: Path) -> int:
    try:
        # K0lb3/texture2ddecoder (MIT), Crunch unpacking and BC3 decoding.
        from texture2ddecoder import decode_bc3, unpack_crunch
    except ImportError as error:
        raise ValueError("export requires texture2ddecoder (tested with 1.0.6)") from error

    output.mkdir(parents=True, exist_ok=True)
    frames = []
    for texture, img, frame in _read_textures(obb):
        width, height = frame["canvas_width"], frame["canvas_height"]
        try:
            # texture2ddecoder unpacks the Crunch base mip to BC3 and decodes it as BGRA.
            blocks = unpack_crunch(texture)
            if len(blocks) != ((width + 3) // 4) * ((height + 3) // 4) * 16:
                raise ValueError("unexpected BC3 base mip size")
            pixels = decode_bc3(blocks, width, height)
        except (RuntimeError, ValueError) as error:
            raise ValueError(f"{frame['texture']}: {error}") from error
        with Image.frombytes("RGBA", (width, height), pixels, "raw", "BGRA") as image:
            image.save(output / frame["png"])
        (output / frame["img"]).write_bytes(img)
        frames.append(frame)
    (output / "frames.json").write_text(json.dumps(frames, indent=2) + "\n", encoding="utf-8")
    return len(frames)


def _verify_png(path, size):
    with path.open("rb") as stream:
        header = stream.read(26)
        # Like external_resource_store.cpp, check the encoded IHDR depth and color type.
        # Pillow can expose a 16-bit RGB PNG as RGB after reducing its samples to 8 bits.
        if not header.startswith(b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR"):
            raise ValueError("expected a PNG with an IHDR chunk")
        if header[24:26] not in (b"\x08\x02", b"\x08\x06"):
            raise ValueError("expected 8-bit RGB or RGBA")
        actual = struct.unpack_from(">II", header, 16)
        if actual != size:
            raise ValueError(f"expected {size[0]}x{size[1]}, got {actual[0]}x{actual[1]}")
        stream.seek(0)
        with Image.open(stream, formats=("PNG",)) as image:
            image.verify()
        stream.seek(0)
        with Image.open(stream, formats=("PNG",)) as image:
            image.load()


def verify_textures(obb: Path, directory: Path) -> list[str]:
    errors = []
    for _, _, frame in _read_textures(obb):
        path = directory / frame["png"]
        try:
            _verify_png(path, (frame["canvas_width"], frame["canvas_height"]))
        except FileNotFoundError:
            errors.append(f"{path}: missing PNG")
        except (OSError, SyntaxError, ValueError) as error:
            errors.append(f"{path}: {error}")
    return errors


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    export = commands.add_parser("export", help="write original PNGs, .img files and frames.json")
    export.add_argument("directory", type=Path, nargs="?", default=DEFAULT_PREVIEW)
    verify = commands.add_parser("verify", help="check the ten replacement PNGs in a flat directory")
    verify.add_argument("directory", type=Path, nargs="?", default=DEFAULT_REPLACEMENTS)
    for command in (export, verify):
        command.add_argument("--obb", type=Path, default=DEFAULT_OBB, help="read-only source archive")
    args = parser.parse_args(argv)

    try:
        if args.command == "export":
            count = export_textures(args.obb, args.directory)
            print(f"Exported {count} textures to {args.directory}")
        else:
            errors = verify_textures(args.obb, args.directory)
            if errors:
                print("\n".join(errors), file=sys.stderr)
                return 1
            print(f"Verified {len(TEXTURES)} PNGs in {args.directory}")
    except (OSError, ValueError, zlib.error) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
