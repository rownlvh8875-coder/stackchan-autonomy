"""The accelerated owner key must equal standard PBKDF2-HMAC-SHA256."""

import hashlib
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]


def test_engine_matches_hashlib(tmp_path):
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("C++20 compiler required")
    binary = tmp_path / "pbkdf2"
    subprocess.run(
        [compiler, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic"]
        + ["-I", str(ROOT / "core"), str(ROOT / "tests/pbkdf2_sha256_test.cpp"), "-o", str(binary)],
        check=True,
        timeout=120,
    )
    source = (ROOT / "esp_app/main/k151_owner_code.cpp").read_text(encoding="utf-8")
    purpose = source.split('kPurpose[] = "')[1].split('"')[0]
    assert "kIterations = 600'000;" in source
    cases = [("0123456789ABCDEF", purpose + "s" * 16, 600_000), ("password", "salt", 4096)]
    # Every padding length, including salts that need an extra block.
    cases += [("Z" * (n % 64 + 1), "x" * n, n % 3 + 1) for n in range(1, 140)]
    cases += [("k", "salt", n) for n in (1023, 1024, 1025)]
    args = [str(value) for case in cases for value in case]
    run = subprocess.run([str(binary), *args], check=True, capture_output=True, timeout=60)
    expected = [
        hashlib.pbkdf2_hmac("sha256", password.encode(), salt.encode(), count).hex()
        for password, salt, count in cases
    ]
    assert run.stdout.decode().split() == expected
