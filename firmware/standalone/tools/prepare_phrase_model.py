"""Pack the pinned ESP-SR phrase recognizer that listens for the robot's name.

Reads only local files, checks every one against fixtures/phrase_model.json and
never overwrites an existing pack. The recognizer itself needs two folders:
mn7_en, and fst with a list of example phrases that the firmware replaces.
The source is the library's model/multinet_model folder. The format is the library's own pack_model.py.
"""

import argparse
import hashlib
import json
import struct
from pathlib import Path

PIN = json.loads(
    (Path(__file__).resolve().parents[1] / "fixtures/phrase_model.json").read_text(encoding="utf-8")
)
PREFIX = struct.pack(
    "<I32sI",
    len(PIN["models"]),
    PIN["models"][0]["model"].encode("ascii"),
    len(PIN["models"][0]["files"]),
)


def build_pack(directory: Path, pin: dict = PIN) -> bytes:
    models = pin["models"]
    start = 4 + sum(36 + 40 * len(model["files"]) for model in models)
    header = struct.pack("<I", len(models))
    data = b""
    for model in models:
        header += struct.pack("<32sI", model["model"].encode("ascii"), len(model["files"]))
        for file in model["files"]:
            content = (directory / model["model"] / file["file"]).read_bytes()
            if (
                len(content) != file["bytes"]
                or hashlib.sha256(content).hexdigest() != file["sha256"]
            ):
                raise ValueError(f"{file['file']} is not the pinned file")
            name = file["file"].encode("ascii")
            header += struct.pack("<32sII", name, start + len(data), len(content))
            data += content
    pack = header + data
    if (
        len(pack) != pin["pack"]["bytes"]
        or hashlib.sha256(pack).hexdigest() != pin["pack"]["sha256"]
    ):
        raise ValueError("the pack is not the pinned pack")
    return pack


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    pack = build_pack(args.source)
    with args.out.open("xb") as output:
        output.write(pack)
    print(f"PHRASE_PACK_VERIFIED {len(pack)} bytes")


if __name__ == "__main__":
    main()
