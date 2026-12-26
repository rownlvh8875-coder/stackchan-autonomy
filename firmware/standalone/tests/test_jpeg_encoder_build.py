"""The robot's JPEG encoder against a decoder that is not its own."""

import io
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]


def camera_picture(image):
    """RGB picture to YUYV bytes, as the camera sends them."""
    pixels, (width, height) = image.convert("YCbCr").load(), image.size
    out = bytearray()
    for y in range(height):
        for x in range(0, width, 2):
            a, b = pixels[x, y], pixels[x + 1, y]
            out += bytes([a[0], (a[1] + b[1]) // 2, b[0], (a[2] + b[2]) // 2])
    return bytes(out)


def test_jpeg_encoder(tmp_path):
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("C++20 compiler required")
    image_module = pytest.importorskip("PIL.Image")
    from PIL import ImageChops, ImageDraw, ImageStat

    binary = tmp_path / "jpeg_encoder"
    subprocess.run(
        [compiler, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic"]
        + ["-I", str(ROOT / "core"), str(ROOT / "tests/jpeg_encoder_test.cpp"), "-o", str(binary)],
        check=True,
        timeout=120,
    )
    smooth = image_module.linear_gradient("L").resize((320, 240))
    picture = image_module.merge("RGB", (smooth, smooth.rotate(180), smooth.transpose(0)))
    draw = ImageDraw.Draw(picture)
    draw.rectangle((40, 60, 150, 200), fill=(200, 30, 30))
    draw.text((60, 100), "MILK 7", fill="white")
    noise = image_module.effect_noise((320, 240), 120).convert("RGB")
    for source, quality, allowed in ((picture, 60, 4), (picture, 90, 3), (noise, 95, 12)):
        done = subprocess.run(
            [str(binary), "320", "240", str(quality)],
            input=camera_picture(source),
            capture_output=True,
            check=True,
            timeout=30,
        )
        decoded = image_module.open(io.BytesIO(done.stdout))
        assert decoded.format == "JPEG" and decoded.size == (320, 240)
        difference = ImageStat.Stat(ImageChops.difference(decoded.convert("RGB"), source))
        assert max(difference.mean) < allowed
