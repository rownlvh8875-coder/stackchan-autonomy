"""Paired K151 OTA. Run from .local/agent. Only the reviewed local application is eligible."""

import argparse
import hashlib
import json
import os
import re
import secrets
import socket
import struct
import sys
import time
from contextlib import contextmanager

import lan_diag as diag
import lan_voice as voice
from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, utils
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

HERE = diag.HERE
DEVICE = HERE / "private/k151-update.device"
SIGNER = HERE / "private/k151-update.pk8"
PROJECT = b"k151_conversation_review"
SECTOR = 4096
LIMIT = 0x4F0000 - SECTOR
WINDOW = 16


def version(value):
    if not re.fullmatch(r"[a-f0-9]{12}", value):
        raise ValueError("버전 형식 오류")
    return value.encode("ascii")


def create_exclusive(file, data):
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_BINARY", 0)
    with os.fdopen(os.open(file, flags, 0o600), "wb") as stream:
        stream.write(data)
        stream.flush()
        os.fsync(stream.fileno())


def keys():
    raw = DEVICE.read_bytes()
    signer = serialization.load_der_private_key(SIGNER.read_bytes(), password=None)
    if not isinstance(signer, ec.EllipticCurvePrivateKey) or not isinstance(
        signer.curve, ec.SECP256R1
    ):
        raise ValueError("설치 서명 키 오류")
    if (
        len(raw) != 129
        or raw[:32] == raw[32:64]
        or raw[64:]
        != signer.public_key().public_bytes(
            serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint
        )
    ):
        raise ValueError("설치 키 쌍을 확인하세요.")
    return (AESGCM(raw[:32]), AESGCM(raw[32:64])), signer


def prepare():
    if HERE.name != "agent" or HERE.parent.name != ".local":
        raise ValueError("비공개 설치 폴더에서만 실행하세요.")
    DEVICE.parent.mkdir(exist_ok=True)
    if not SIGNER.exists() and not DEVICE.exists():
        signer = ec.generate_private_key(ec.SECP256R1())
        create_exclusive(
            SIGNER,
            signer.private_bytes(
                serialization.Encoding.DER,
                serialization.PrivateFormat.PKCS8,
                serialization.NoEncryption(),
            ),
        )
        create_exclusive(
            DEVICE,
            secrets.token_bytes(64)
            + signer.public_key().public_bytes(
                serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint
            ),
        )
    keys()
    print("노트북 서명 키와 기기용 설치 키 준비 완료")


def reviewed_image(head):
    """Bind the signed bytes to the private build, not a path provided by a network peer."""
    if not re.fullmatch(r"[0-9a-f]{40}", head):
        raise ValueError("전체 커밋 번호가 필요합니다.")
    if any(
        (HERE / p).read_text("ascii").strip() != head
        for p in ("source-head.txt", "b/private-head.txt")
    ):
        raise ValueError("빌드한 커밋과 선택한 커밋이 다릅니다.")
    review = HERE / "b/rehearsal"
    evidence = json.loads((review / "review-manifest.json").read_text("utf8"))
    device, diagnostic, voice_key = (p.read_bytes() for p in (DEVICE, diag.KEY, voice.KEY))
    name = "k151_conversation_review.bin"
    image = (review / name).read_bytes()
    if (
        not SECTOR <= len(image) <= LIMIT
        or len(image) % 16
        or image != (HERE / "b/private" / name).read_bytes()
        or evidence["kind"] != "LOCAL_CONTINUOUS_OWNER_REVIEW"
        or evidence["private_board_policy_embedded"] is not True
        or evidence["psram_console_and_task_config_verified"] is not True
        or evidence["model_in_readonly_app_segment"] is not True
        or evidence["slot_bytes"] != LIMIT + SECTOR
        or evidence["erase_span_bytes"] != (len(image) + SECTOR - 1) // SECTOR * SECTOR
        or evidence["source_head"] != head
        or evidence["app_version"] != head[:12]
        or evidence["write_bytes"] != len(image)
        or evidence["image_sha256"] != hashlib.sha256(image).hexdigest()
        or image[0] != 0xE9
        or image[12:14] != b"\x09\x00"
        or image[23] != 1
        or image[32:36] != b"\x32\x54\xcd\xab"
        or image[48:61] != version(head[:12]) + b"\0"
        or image[80:112].split(b"\0", 1)[0] != PROJECT
        or hashlib.sha256(image[:-32]).digest() != image[-32:]
        or (len(device), len(diagnostic), len(voice_key)) != (129, 64, 64)
        or len({device[:64], diagnostic, voice_key}) != 3
        or not all(data in image for data in (device, diagnostic, voice_key))
        or SIGNER.read_bytes() in image
    ):
        raise ValueError("검사된 자비스 전용 이미지와 일치하지 않습니다.")
    return image


def header(signer, challenge, op, current, target, image):
    if op not in (b"S", b"I", b"C") or len(challenge) != 16:
        raise ValueError("설치 요청 형식 오류")
    if op == b"I":
        if current == target or not SECTOR <= len(image) <= LIMIT or len(image) % 16:
            raise ValueError("설치할 새 버전과 크기를 확인하세요.")
    elif current != target or image:
        raise ValueError("상태 확인에는 이미지를 전송하지 않습니다.")
    prefix = (
        b"JOT1"
        + struct.pack("!I", int(time.time()))
        + op
        + version(current)
        + version(target)
        + struct.pack("!I", len(image))
        + (hashlib.sha256(image).digest() if image else bytes(32))
    )
    der = signer.sign(prefix + challenge, ec.ECDSA(hashes.SHA256()))
    return prefix + b"".join(n.to_bytes(32, "big") for n in utils.decode_dss_signature(der))


@contextmanager
def session(op, current, target, image=b""):
    pair, signer = keys()
    with voice.connect(diag.wifi(), update=True) as sock:
        channel = voice.Channel(sock, pair)
        channel.send(header(signer, channel.challenge, op, current, target, image))
        yield channel


def expect(channel, data, seconds=12):
    if channel.receive(time.monotonic() + seconds) != data:
        raise ValueError("기기의 인증된 설치 응답이 예상과 다릅니다.")


def status(current):
    with session(b"S", current, current) as ch:
        row = ch.receive(time.monotonic() + 8)
    if len(row) != 15 or row[:1] != b"R" or max(row[1:3]) > 1 or row[3:] != version(current):
        raise ValueError("설치 버전 또는 앱 위치 확인 실패")
    return row[1], bool(row[2])


def transfer(channel, image, target_slot):
    expect(channel, b"R" + bytes([target_slot]))
    digest = hashlib.sha256(image).digest()
    for start in range(0, len(image), SECTOR):
        channel.send(image[start : start + SECTOR])
        end = start + SECTOR
        if end < len(image) and end % (WINDOW * SECTOR) == 0:
            expect(channel, b"A")
            if end % (8 * WINDOW * SECTOR) == 0:
                print(f"검사하며 전송 중 {end * 100 // len(image)}%", flush=True)
        else:
            time.sleep(0.012)
    expect(channel, b"V" + digest, 35)
    print("기기에서 읽어 검증한 이미지와 일치합니다. 시험 부팅을 요청합니다.", flush=True)
    channel.send(b"B" + digest)
    expect(channel, b"K")


def ready(lan, deadline):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind((str(lan.ip), 0))
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_TTL, 1)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        try:
            host = diag.peer(lan, diag.PEER.read_text("ascii").strip())
        except (FileNotFoundError, ValueError):
            host = None
        pair = diag.keys()
        # A preceding authenticated snapshot can consume the 250 ms
        # diagnostic slot. Retry the paired address once after that slot
        # before assuming DHCP changed it. Never extend the caller's wait.
        quick = host is not None
        while (started := time.monotonic()) < deadline:
            timeout = min(0.32 if quick else 1.2, deadline - started)
            try:
                source, row = diag.read_once(sock, pair, lan, host, timeout)
                # DHCP may have changed after the restart. Only use the address
                # returned by the existing authenticated diagnostic exchange.
                if host != source:
                    host = diag.peer(lan, source)
                    diag.PEER.write_text(host, "ascii")
                if row["state"] == 2 and time.monotonic() < deadline:
                    return row
            except (TimeoutError, ConnectionResetError):
                if quick:
                    quick = False
                    time.sleep(max(0, started + timeout - time.monotonic()))
                    continue
                host = None
            quick = False
            time.sleep(max(0, min(1, deadline - time.monotonic())))
    raise TimeoutError("호출 대기 확인 실패")


def install(head, current):
    image = reviewed_image(head)
    target = head[:12]
    lan = diag.wifi()
    old = ready(lan, time.monotonic() + 8)
    if old["version"] != current or current == target:
        raise ValueError("기존 버전과 대상 버전을 확인하세요.")
    time.sleep(0.6)
    slot, trial = status(current)
    if trial:
        raise ValueError("기존 시험 부팅이 끝나지 않았습니다.")
    time.sleep(1.0)
    print(f"OTA{slot} {current} → OTA{1 - slot} {target}, {len(image)}바이트", flush=True)
    with session(b"I", current, target, image) as channel:
        transfer(channel, image, 1 - slot)
    time.sleep(7)
    deadline = time.monotonic() + 123
    row = ready(lan, deadline)
    if row["boot"] == old["boot"] or row["version"] != target:
        raise ValueError("새 버전으로 재부팅되지 않았습니다.")
    time.sleep(1)
    if status(target) != (1 - slot, True):
        raise ValueError("시험 부팅 위치가 다릅니다.")
    # The trial must also be able to exchange voice packets. Echo is local
    # only and never opens a model session or plays the diagnostic samples.
    time.sleep(1)
    sample = secrets.token_bytes(4800)
    if voice.ask(sample, echo=True).pcm != sample:
        raise ValueError("시험 부팅 음성 통신 검사 실패")
    print("시험 부팅에서 무선 음성 경로 왕복 확인 완료", flush=True)
    time.sleep(5)
    check = ready(lan, deadline)
    if check["boot"] != row["boot"] or check["version"] != target:
        raise ValueError("시험 부팅이 유지되지 않습니다.")
    time.sleep(0.6)
    with session(b"C", target, target) as channel:
        expect(channel, b"K")
    time.sleep(1)
    if status(target) != (1 - slot, False):
        raise ValueError("설치 확정 상태 확인 실패")
    print(f"OTA{1 - slot} {target} 설치 확정, 호출 대기 확인")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=["prepare", "status", "check", "install"])
    parser.add_argument("--from-version")
    parser.add_argument("--commit")
    args = parser.parse_args()
    try:
        if args.mode == "prepare":
            prepare()
        elif args.mode == "status":
            current = ready(diag.wifi(), time.monotonic() + 10)["version"]
            time.sleep(0.6)
            slot, trial = status(current)
            print(f"{current} OTA{slot} " + ("시험 부팅" if trial else "확정"))
        elif args.mode == "check" and args.commit:
            keys()
            print("검증된 이미지 크기", len(reviewed_image(args.commit)))
        elif args.mode == "install" and args.commit and args.from_version:
            install(args.commit, args.from_version)
        else:
            parser.error("설치할 커밋과 현재 버전을 지정하세요.")
    except (OSError, EOFError, InvalidTag, ValueError, KeyError, TypeError) as exc:
        print(
            "설치를 확정하지 못했습니다. 재전송 전에 status로 확인하세요.",
            type(exc).__name__,
            file=sys.stderr,
        )
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
