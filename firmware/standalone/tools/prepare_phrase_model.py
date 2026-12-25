"""Pack the pinned ESP-SR phrase recognizer that listens for the robot's name.

Reads only local files, checks every one against fixtures/phrase_model.json and
never overwrites an existing pack. The format is the library's own pack_model.py.
"""

import argparse
import hashlib
import json
import struct
from pathlib import Path

PIN = json.loads(
    (Path(__file__).resolve().parents[1] / "fixtures/phrase_model.json").read_text(encoding="utf-8")
)
PREFIX = struct.pack("<I32sI", 1, PIN["model"].encode("ascii"), len(PIN["files"]))


def build_pack(directory: Path, pin: dict = PIN) -> bytes:
    header = struct.pack("<I32sI", 1, pin["model"].encode("ascii"), len(pin["files"]))
    start = len(header) + 40 * len(pin["files"])
    data = b""
    for file in pin["files"]:
        content = (directory / file["file"]).read_bytes()
        if (
            len(content) != file["bytes"]
            or hashlib.sha256(content).hexdigest() != file["sha256"]
            or file["offset"] != start + len(data)
        ):
            raise ValueError(f"{file['file']} is not the pinned file")
        header += struct.pack("<32sII", file["file"].encode("ascii"), file["offset"], len(content))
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
