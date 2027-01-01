import base64
import io
import json
import struct
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from PIL import Image

from compiler.template_lab.__main__ import main
from compiler.template_lab.ui_textures import TEXTURES
from tests.obb_test_helper import pack_obb


class UiTexturesTests(unittest.TestCase):
    def setUp(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.preview = root / "preview"
        self.obb = root / "common.obb"
        self.img = struct.pack("<5I", 3, 2, 1, 4, 2)
        # A synthetic archive serves both commands. Only export asks the decoder for pixels.
        crunch = b"Hx" + bytes(10) + struct.pack(">HHBBB", 8, 4, 1, 1, 2) + bytes(128)
        files = []
        for name in (*TEXTURES, "other-texture"):
            for extension, data in (("ktx", crunch), ("img", self.img)):
                filename = f"{name}.{extension}"
                (root / filename).write_bytes(data)
                files.append({"name": filename, "original_name": filename, "is_compressed": True})
        pack_obb(root, {"extracted_files": files}, self.obb)

    def run_cli(self, command):
        stdout = io.StringIO()
        stderr = io.StringIO()
        if command == "export":
            args = ["export-ui-textures", "--output-dir"]
        else:
            args = ["verify-ui-textures", "--input-dir"]
        with redirect_stdout(stdout), redirect_stderr(stderr):
            status = main([*args, str(self.preview), "--obb", str(self.obb)])
        return status, stdout.getvalue(), stderr.getvalue()

    def test_export_preserves_canvas_and_original_img(self):
        decoder = SimpleNamespace(
            unpack_crunch=lambda _data: bytes(32),
            decode_bc3=lambda _blocks, width, height: bytes((7, 11, 29, 151)) * width * height,
        )
        with patch.dict("sys.modules", {"texture2ddecoder": decoder}):
            status, stdout, stderr = self.run_cli("export")
        self.assertEqual(status, 0, stderr)
        self.assertIn("Exported 10 textures", stdout)

        expected_files = {f"{name}.{ext}" for name in TEXTURES for ext in ("png", "img")}
        self.assertEqual({path.name for path in self.preview.iterdir()}, expected_files | {"frames.json"})
        frames = json.loads((self.preview / "frames.json").read_text(encoding="utf-8"))
        self.assertEqual([frame["texture"] for frame in frames], [f"{name}.ktx" for name in TEXTURES])
        for frame in frames:
            with self.subTest(texture=frame["texture"]):
                self.assertEqual((self.preview / frame["img"]).read_bytes(), self.img)
                self.assertEqual((frame["canvas_width"], frame["canvas_height"]), (8, 4))
                self.assertEqual(
                    tuple(frame[key] for key in (
                        "img_version", "logical_width", "logical_height", "pixel_width", "pixel_height",
                    )),
                    (3, 2, 1, 4, 2),
                )
                with Image.open(self.preview / frame["png"]) as image:
                    self.assertEqual((image.mode, image.size), ("RGBA", (8, 4)))
                    self.assertEqual(image.getpixel((0, 0)), (29, 11, 7, 151))

    def test_verify_requires_all_ten_compatible_pngs(self):
        self.preview.mkdir()
        paths = [self.preview / f"{name}.png" for name in TEXTURES]
        for index, path in enumerate(paths):
            Image.new("RGB" if index % 2 else "RGBA", (8, 4)).save(path)
        with patch.dict("sys.modules", {"texture2ddecoder": None}):
            status, stdout, stderr = self.run_cli("verify")
        self.assertEqual(status, 0, stderr)
        self.assertIn("Verified 10 PNGs", stdout)

        Image.new("RGB", (4, 2)).save(paths[0])
        Image.new("P", (8, 4)).save(paths[1])
        paths[2].unlink()
        Image.new("RGB", (8, 4)).save(paths[3], format="BMP")

        # A 1x1 16-bit RGB PNG that Pillow opens as RGB.
        paths[4].write_bytes(base64.b64decode(
            "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABEAIAAADA54+dAAAAD0lEQVR4nGMQMnEOSS0DAAS/AbnSixqCAAAAAElFTkSuQmCC"
        ))
        with paths[5].open("r+b") as stream:
            stream.truncate(33)

        status, _, stderr = self.run_cli("verify")
        self.assertEqual(status, 1)
        errors = stderr.splitlines()
        self.assertEqual(len(errors), 6)
        for path, error in zip(paths, errors):
            self.assertIn(str(path), error)
        self.assertIn("expected 8x4, got 4x2", errors[0])
        self.assertIn("expected 8-bit RGB or RGBA", errors[1])
        self.assertIn("missing PNG", errors[2])
        self.assertIn("expected a PNG", errors[3])
        self.assertIn("expected 8-bit RGB or RGBA", errors[4])


if __name__ == "__main__":
    unittest.main()
