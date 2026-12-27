"""Paired K151 diagnostics over local Wi-Fi. No remote control or cloud requests."""

import argparse
import ipaddress
import json
import math
import os
import re
import secrets
import socket
import statistics
import struct
import subprocess
import time
from contextlib import contextmanager
from pathlib import Path

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from read_live_log import describe

PORT = 45151
HERE = Path(__file__).resolve().parent
KEY = HERE / "private" / "k151-lan.key"
PEER = HERE / "private" / "k151-lan.peer"
LAN = tuple(map(ipaddress.ip_network, ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")))
STATES = (
    "시작",
    "연결 중",
    "호출 대기",
    "질문 대기",
    "인식 중",
    "응답 준비",
    "음성 합성",
    "재생 중",
    "답변 종료",
    "시험 종료",
    "재시작 대기",
    "한도 확인",
    "확인 완료",
    "시각 동기화",
    "오디오 준비",
    "질문 듣기",
    "질문 없음",
    "소음 대기",
    "한도 대기",
    "응답 실패",
    "이어 듣기",
    "알람",
    "카메라",
)
FIELDS = (
    "boot",
    "uptime_ms",
    "state",
    "rssi",
    "heap",
    "wakes",
    "near",
    "turns",
    "answer",
    "fired",
    "score",
    "needed",
    "camera_attempts",
    "camera_step",
    "brightness",
    "contrast",
    "jpeg_bytes",
)


def prepare():
    if HERE.name != "agent" or HERE.parent.name != ".local":
        raise ValueError("개인 설치 폴더에서만 준비할 수 있습니다.")
    KEY.parent.mkdir(exist_ok=True)
    if not KEY.exists():
        # O_EXCL: pairing must never overwrite a key used by installed firmware.
        with os.fdopen(
            os.open(KEY, os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_BINARY", 0), 0o600),
            "wb",
        ) as f:
            f.write(secrets.token_bytes(64))
    keys()
    print("전용 진단 키 준비 완료. 개인 빌드와 설치 후 사용할 수 있습니다.")


def keys():
    material = KEY.read_bytes()
    if len(material) != 64 or material[:32] == material[32:]:
        raise ValueError("진단 키를 확인하세요.")
    return AESGCM(material[:32]), AESGCM(material[32:])


def interface(text):
    lan = ipaddress.IPv4Interface(text)
    if not any(lan.network.subnet_of(block) for block in LAN) or lan.network.prefixlen > 30:
        raise ValueError("사설 Wi-Fi 주소와 서브넷이 필요합니다.")
    return lan


def _windows_wifi():
    """Same filter as NetworkInterface, without launching PowerShell per turn."""
    import ctypes as c

    # iptypes.h: IP_ADAPTER_ADDRESSES_LH through OperStatus, and
    # IP_ADAPTER_UNICAST_ADDRESS_LH through OnLinkPrefixLength.
    u32, ptr = c.c_uint32, c.c_void_p

    class Adapter(c.Structure):
        _fields_ = [
            ("length", u32),
            ("index", u32),
            ("next", ptr),
            ("name", ptr),
            ("unicast", ptr),
            ("unused", ptr * 6),
            ("reserved", u32 * 5),
            ("kind", u32),
            ("status", u32),
        ]

    class Address(c.Structure):
        _fields_ = [
            ("sockaddr", ptr),
            ("size", c.c_int),
        ]

    class Unicast(c.Structure):
        _fields_ = [
            ("length", u32),
            ("flags", u32),
            ("next", ptr),
            ("address", Address),
            ("origin", u32 * 2),
            ("dad", u32),
            ("lifetime", u32 * 3),
            ("prefix", c.c_uint8),
        ]

    query = c.WinDLL("iphlpapi").GetAdaptersAddresses
    query.argtypes = [u32, u32, ptr, ptr, c.POINTER(u32)]
    query.restype = u32
    size = u32(15360)
    for _ in range(3):
        buf = c.create_string_buffer(size.value)
        rc = query(socket.AF_INET, 0x0E, None, buf, c.byref(size))
        if rc == 0:
            break
        if rc != 111 or size.value > 4 * 1024 * 1024:  # ERROR_BUFFER_OVERFLOW
            raise OSError("adapter query failed")
    else:
        raise OSError("adapter list changed")
    rows = []
    at = c.addressof(buf)
    while at:
        nic = Adapter.from_address(at)
        if nic.length < c.sizeof(Adapter):
            raise OSError("unsupported adapter record")
        at = nic.next
        if nic.kind != 71 or nic.status != 1:  # IEEE 802.11, Up
            continue
        item = nic.unicast
        while item:
            u = Unicast.from_address(item)
            if u.length < c.sizeof(Unicast):
                raise OSError("unsupported address record")
            item = u.next
            if u.dad != 4 or not u.address.sockaddr or u.address.size < 16:  # Preferred
                continue
            raw = c.string_at(u.address.sockaddr, 8)
            if int.from_bytes(raw[:2], "little") == socket.AF_INET:
                rows.append(f"{socket.inet_ntoa(raw[4:])}/{u.prefix}")
    return rows


def _powershell_wifi():
    command = (
        "[Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces() | "
        "Where-Object { $_.OperationalStatus -eq 'Up' -and "
        "$_.NetworkInterfaceType -eq 'Wireless80211' } | ForEach-Object { "
        "$_.GetIPProperties().UnicastAddresses | Where-Object { "
        "$_.Address.AddressFamily -eq 'InterNetwork' -and "
        "$_.DuplicateAddressDetectionState -eq 'Preferred' } | ForEach-Object { "
        "$_.Address.IPAddressToString + '/' + $_.IPv4Mask.IPAddressToString } }"
    )
    return (
        subprocess.run(
            ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", command],
            capture_output=True,
            timeout=20,
            check=True,
        )
        .stdout.decode("ascii")
        .split()
    )


def wifi():
    try:
        rows = _windows_wifi() if os.name == "nt" else _powershell_wifi()
    except (OSError, AttributeError):
        rows = _powershell_wifi()
    if len(rows) != 1:
        raise ValueError("Wi-Fi를 하나만 연결하거나 --interface IPv4/접두사길이를 지정하세요.")
    return interface(rows[0])


def peer(lan, text):
    addr = ipaddress.IPv4Address(text)
    if addr not in lan.network or addr in (
        lan.ip,
        lan.network.broadcast_address,
        lan.network.network_address,
    ):
        raise ValueError("같은 사설망의 기기만 조회할 수 있습니다.")
    return str(addr)


def usb_address(name):
    """Optional first contact on networks that block broadcast. Never open USB otherwise."""
    import serial

    if not re.fullmatch(r"COM[1-9]\d{0,2}", name):
        raise ValueError("포트 이름을 확인하세요.")
    with serial.Serial(port=None, baudrate=115200, timeout=0.25, write_timeout=1) as port:
        port.dtr = port.rts = False
        port.port = name
        port.open()
        end = time.monotonic() + 9
        after = 0
        while time.monotonic() < end:
            if time.monotonic() >= after:
                port.write(b"K151_LOG_V1?\n")
                after = time.monotonic() + 1.6
            match = re.fullmatch(rb"K151_LAN_V1 (\d{1,10})\r?\n", port.read_until(b"\n", 768))
            if match and int(match[1]):
                return str(ipaddress.IPv4Address(int(match[1])))
    raise ValueError("USB에서 무선 진단 주소를 받지 못했습니다.")


def query(cipher, origin):
    nonce = secrets.token_bytes(12)
    plain = struct.pack("!I4sH", int(time.time()), socket.inet_aton(origin[0]), origin[1])
    return b"JDQ1" + nonce + cipher.encrypt(nonce, plain, b"JDQ1")


def decode(cipher, packet, request):
    if not 32 < len(packet) <= 960 or not packet.startswith(b"JDR1"):
        raise ValueError
    message = cipher.decrypt(packet[4:16], packet[16:], request)
    prefix, log = message.split(b"\n", 1)
    fields = prefix.split()
    names = FIELDS + ("lead_count", "lead_ms") if fields[:1] == [b"J2"] else FIELDS
    if (
        len(fields) != 2 + len(names)
        or fields[0] not in (b"J1", b"J2")
        or not re.fullmatch(rb"[0-9a-f]{12}", fields[1])
        or any(not re.fullmatch(rb"-?\d{1,16}", x) for x in fields[2:])
    ):
        raise ValueError
    data = dict(zip(names, map(int, fields[2:]), strict=True))
    if (
        not 0 <= data["state"] < len(STATES)
        or data.get("lead_ms", 0) > 1200
        or data.get("lead_ms", 0) % 10
        or not -127 <= data["rssi"] <= 0
        or any(v < 0 for k, v in data.items() if k != "rssi")
    ):
        raise ValueError
    describe(log)  # Validate the same bounded 12-row payload as the USB reader.
    return {"version": fields[1].decode("ascii"), **data, "log": log.decode("ascii")}


def read_once(sock, pair, lan, target, timeout):
    request = query(pair[0], sock.getsockname())
    start = time.monotonic()
    sock.sendto(request, (target or str(lan.network.broadcast_address), PORT))
    while (remaining := start + timeout - time.monotonic()) > 0:
        sock.settimeout(remaining)
        try:
            packet, (source, port) = sock.recvfrom(1024)
            if port != PORT or (target and target != source):
                continue
            peer(lan, source)
            data = decode(pair[1], packet, request)
        except (ValueError, InvalidTag, UnicodeError):
            continue
        data["rtt_ms"] = round((time.monotonic() - start) * 1000, 2)
        return source, data
    raise TimeoutError


@contextmanager
def playback_monitor():
    """Read one paired robot throughout the speaker test, without discovery."""
    lan, pair = wifi(), keys()
    target = peer(lan, PEER.read_text("ascii").strip())
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.bind((str(lan.ip), 0))
        probe.setsockopt(socket.IPPROTO_IP, socket.IP_TTL, 1)
        _, start = read_once(probe, pair, lan, target, 1.5)
        if start["state"] != 2:
            raise RuntimeError("로봇의 호출 대기를 먼저 확인하세요.")

        def read():
            _, row = read_once(probe, pair, lan, target, 0.5)
            if (row["boot"], row["version"]) != (start["boot"], start["version"]):
                raise RuntimeError("시험 중 로봇이 재시작되거나 바뀌었습니다.")
            return row

        yield read


def playback_cue(step, note, read, clock=time.monotonic):
    """Keep draining USB. Require about one second of verified playback before speaking."""
    deadline = clock() + 22
    playing = None
    last_query = None
    while clock() < deadline:
        if step(0.16, "4 (8|19|2)"):
            note("ended before live cue")
            return False
        if last_query is not None and clock() - last_query < 0.30:
            continue
        last_query = clock()
        try:
            row = read()
        except (TimeoutError, ConnectionResetError):
            playing = None
            continue
        if row["state"] != 7:
            playing = None
        elif playing is None:
            playing = clock()
            note("playback detected", row["turns"], row["rssi"])
        elif clock() - playing >= 0.93:
            note("over cue", round(clock() - playing, 3), row["rssi"])
            return True
    note("no verified playback")
    return False


def render(data, details):
    signal = f"{data['rssi']}dBm" if data["rssi"] else "미측정"
    print(
        f"{time.strftime('%H:%M:%S')}  {data['version']}  {STATES[data['state']]}  "
        f"{signal}  왕복 {data['rtt_ms']}ms  가동 {data['uptime_ms'] // 1000}초  "
        f"호출 {data['wakes']}  대화 {data['turns']}",
        flush=True,
    )
    if details:
        print(
            f"최근 중단 블록 {data['fired']}  감지 점수 {data['score']}/{data['needed']}  "
            f"카메라 시도 {data['camera_attempts']}  단계 {data['camera_step']}  "
            f"밝기 {data['brightness']}  명암 {data['contrast']}  내부 여유 {data['heap']}바이트"
        )
        print(*describe(data["log"].encode("ascii")), sep="\n", flush=True)


def summary(samples, total):
    times = sorted(s["rtt_ms"] for s in samples)
    signals = [s["rssi"] for s in samples if s["rssi"]]
    return {
        "samples": total,
        "received": len(times),
        "missed": total - len(times),
        "median_ms": statistics.median(times) if times else None,
        "p95_ms": times[math.ceil(0.95 * len(times)) - 1] if times else None,
        "min_rssi": min(signals, default=None),
        "max_rssi": max(signals, default=None),
        "reboots": sum(b["boot"] != a["boot"] for a, b in zip(samples, samples[1:])),
    }


def run(args):
    if args.mode == "prepare":
        prepare()
        return 0
    pair = keys()
    lan = interface(args.interface) if args.interface else wifi()
    target = None
    if args.usb_address:
        target = peer(lan, usb_address(args.usb_address))
    elif args.host:
        target = peer(lan, args.host)
    elif not args.discover and PEER.is_file():
        try:
            target = peer(lan, PEER.read_text("ascii").strip())
        except ValueError:
            pass
    status = args.mode == "status"
    count = args.count or {"test": 20, "watch": 60, "status": 3}[args.mode]
    if not 1 <= count <= 86400 or not 0.35 <= args.interval <= 60:
        raise ValueError("횟수는 1~86400, 간격은 0.35~60초를 사용하세요.")
    samples = []
    last = None
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_TTL, 1)
        sock.bind((str(lan.ip), 0))
        for index in range(count):
            if index:
                time.sleep(args.interval)
            try:
                source, row = read_once(sock, pair, lan, target, 1.2)
            except (TimeoutError, ConnectionResetError):
                if not args.host:
                    target = None
                if not args.json:
                    print(f"{index + 1}회 응답 없음", flush=True)
                continue
            if target != source or not PEER.is_file():
                PEER.write_text(source, encoding="ascii")
            target = source
            if args.json:
                print(json.dumps(row), flush=True)
            else:
                render(row, status or (args.mode == "watch" and row["log"] != last))
            last = row["log"]
            samples.append({k: row[k] for k in ("rtt_ms", "rssi", "boot")})
            if status:
                return 0
    result = summary(samples, count)
    if args.json:
        print(json.dumps(result))
    elif samples:
        print(
            f"응답 {len(samples)}/{count}  왕복 중앙값 {result['median_ms']:.1f}ms  "
            f"95백분위 {result['p95_ms']:.1f}ms  관측된 재부팅 {result['reboots']}회"
        )
    if not samples:
        raise ValueError("인증된 응답 없음. Wi-Fi, 전원, 시각, 공유기 기기 격리를 확인하세요.")
    return 0 if len(samples) == count and not result["reboots"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "mode", choices=["prepare", "status", "test", "watch"], nargs="?", default="status"
    )
    parser.add_argument("--count", type=int)
    parser.add_argument("--interval", type=float, default=1.0)
    parser.add_argument("--interface")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--host")
    group.add_argument("--usb-address", metavar="COM3")
    group.add_argument("--discover", action="store_true")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    try:
        return run(args)
    except ValueError as error:
        parser.exit(2, f"진단 실패. {error}\n")
    except (OSError, subprocess.SubprocessError):
        parser.exit(2, "진단 환경과 전용 키 파일, 네트워크 연결을 확인하세요.\n")


if __name__ == "__main__":
    raise SystemExit(main())
