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
    "ok short_pack not_in_flash wrong_pack stop_while_checking in_use one_model no_phrase_folder other_model "
    "no_memory bad_rate bad_phrase refused_phrase "
    "no_task stuck_task threads"
).split()


@pytest.fixture(scope="module")
def binary(tmp_path_factory):
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("C++20 compiler required")
    out = tmp_path_factory.mktemp("phrase") / "phrase"
    command = [
        compiler,
        "-std=c++20",
        "-O1",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-pedantic",
        "-pthread",
    ]
    command += ["-isystem", str(BASE / "tests/sdk_esp_sr_2_4_7")]
    for folder in ("tests/idf_partition_doubles", "tests/codec_io_doubles", "core", "esp_app/main"):
        command += ["-I", str(BASE / folder)]
    command += [str(BASE / "tests/k151_phrase_wake_test.cpp"), str(APP / "k151_phrase_wake.cpp")]
    built = subprocess.run([*command, "-o", str(out)], capture_output=True, text=True, timeout=120)
    assert built.returncode == 0, built.stderr
    return out


def test_rest_while_quiet_and_catch_the_first_sound(tmp_path):
    compiler = shutil.which("g++")
    if compiler is None:
        pytest.skip("C++20 compiler required")
    out = tmp_path / "gate"
    command = [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pedantic"]
    command += ["-I", str(BASE / "core"), str(BASE / "tests/speech_gate_test.cpp")]
    built = subprocess.run([*command, "-o", str(out)], capture_output=True, text=True, timeout=120)
    assert built.returncode == 0, built.stderr
    ran = subprocess.run([str(out)], capture_output=True, text=True, timeout=20)
    assert ran.returncode == 0, ran.stderr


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
    assert f'kModel[] = "{phrase.PIN["models"][0]["model"]}"' in source


def test_name_sounds_use_the_model_letters():
    letters = set("aNbVcLFdSBReDfgGhKWiTMZjkPlmnYopqrstuvw ")
    sounds = re.findall(
        r'NameSound\{"([\w ]+)", "([^"]+)", kName\w+\}', (BASE / "core/robot_name.hpp").read_text()
    )
    assert sounds and len({label for label, _ in sounds}) == len(sounds)
    assert all(set(phonemes) <= letters for _, phonemes in sounds)


def test_pack_rejects_a_changed_file(tmp_path):
    def text(name):
        return name.encode().ljust(32, b"\0")

    def number(value):
        return value.to_bytes(4, "little")

    models, contents = [], {"m": b"model", "fst": b"1,A,c"}
    for name, data in contents.items():
        (tmp_path / name).mkdir()
        (tmp_path / name / "data").write_bytes(data)
        digest = hashlib.sha256(data).hexdigest()
        models.append({"model": name, "files": [{"file": "data", "bytes": 5, "sha256": digest}]})
    pack = number(2)
    for offset, name in ((156, "m"), (161, "fst")):
        pack += text(name) + number(1) + text("data") + number(offset) + number(5)
    pack += b"model1,A,c"
    pin = {"models": models, "pack": {"bytes": len(pack), "sha256": "0" * 64}}
    with pytest.raises(ValueError):
        phrase.build_pack(tmp_path, pin)
    pin["pack"]["sha256"] = hashlib.sha256(pack).hexdigest()
    assert phrase.build_pack(tmp_path, pin) == pack
    (tmp_path / "fst/data").write_bytes(b"other")
    with pytest.raises(ValueError):
        phrase.build_pack(tmp_path, pin)


def test_unused_english_dictionary_stays_out_of_the_image():
    source = (APP / "k151_phrase_wake.cpp").read_text()
    assert 'extern "C" char* flite_g2p(const char*, int) { return nullptr; }' in source
    # Spelled words would need the dictionary.
    assert not re.search(r"esp_mn_commands_(add|modify)\(", source)
