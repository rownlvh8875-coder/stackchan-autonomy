"""The pinned phrase model and the name listener around it, with SDK doubles."""

import hashlib
import re
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

BASE = Path(__file__).resolve().parents[1]
APP = BASE / "esp_app/main"
sys.path.insert(0, str(BASE / "tools"))
import prepare_phrase_model as phrase  # noqa: E402

CASES = (
    "ok short_pack not_in_flash wrong_pack stop_while_checking in_use two_models other_model "
    "no_memory bad_rate bad_phrase refused_phrase"
).split()


@pytest.fixture(scope="module")
def binary(tmp_path_factory):
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("C++20 compiler required")
    out = tmp_path_factory.mktemp("phrase") / "phrase"
    command = [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pedantic"]
    command += ["-isystem", str(BASE / "tests/sdk_esp_sr_2_4_7")]
    for folder in ("tests/idf_partition_doubles", "tests/codec_io_doubles", "core", "esp_app/main"):
        command += ["-I", str(BASE / folder)]
    command += [str(BASE / "tests/k151_phrase_wake_test.cpp"), str(APP / "k151_phrase_wake.cpp")]
    built = subprocess.run([*command, "-o", str(out)], capture_output=True, text=True, timeout=120)
    assert built.returncode == 0, built.stderr
    return out


@pytest.mark.parametrize("case", CASES)
def test_name_listener_lifecycle(binary, case):
    ran = subprocess.run([str(binary), case], capture_output=True, text=True, timeout=20)
    assert ran.returncode == 0, ran.stderr


def test_firmware_accepts_only_the_pinned_pack():
    pin = phrase.PIN["pack"]
    source = (APP / "k151_phrase_wake.cpp").read_text()
    digest = "".join(
        re.findall(r"0x([0-9a-f]{2})[,}]", source.split("kPackSha256{")[1].split(";")[0])
    )
    assert digest == pin["sha256"] and f"kPackBytes = {pin['bytes']};" in source
    assert pin["sha256"] in (APP / "CMakeLists.txt").read_text()
    assert f'kModel[] = "{phrase.PIN["model"]}"' in source


def test_name_sounds_use_the_model_letters():
    letters = set("aNbVcLFdSBReDfgGhKWiTMZjkPlmnYopqrstuvw ")
    sounds = re.findall(
        r'NameSound\{"(\w+)", "([^"]+)"\}', (BASE / "core/robot_name.hpp").read_text()
    )
    assert sounds and len({label for label, _ in sounds}) == len(sounds)
    assert all(set(phonemes) <= letters for _, phonemes in sounds)


def test_pack_rejects_a_changed_file(tmp_path):
    data = b"model"
    (tmp_path / "data").write_bytes(data)
    digest = hashlib.sha256(data).hexdigest()
    files = [{"file": "data", "offset": 80, "bytes": 5, "sha256": digest}]
    pin = {"model": "m", "files": files, "pack": {"bytes": 85, "sha256": "0" * 64}}
    with pytest.raises(ValueError):
        phrase.build_pack(tmp_path, pin)
    pack = (1).to_bytes(4, "little") + b"m".ljust(32, b"\0") + (1).to_bytes(4, "little")
    pack += b"data".ljust(32, b"\0") + (80).to_bytes(4, "little") + (5).to_bytes(4, "little") + data
    pin["pack"] = {"bytes": len(pack), "sha256": hashlib.sha256(pack).hexdigest()}
    assert phrase.build_pack(tmp_path, pin) == pack
    (tmp_path / "data").write_bytes(b"other")
    with pytest.raises(ValueError):
        phrase.build_pack(tmp_path, pin)


def test_unused_english_dictionary_stays_out_of_the_image():
    source = (APP / "k151_phrase_wake.cpp").read_text()
    assert 'extern "C" char* flite_g2p(const char*, int) { return nullptr; }' in source
    # Spelled words would need the dictionary.
    assert not re.search(r"esp_mn_commands_(add|modify)\(", source)
