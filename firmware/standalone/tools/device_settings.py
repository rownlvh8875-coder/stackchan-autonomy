"""Build the settings sector that lets the robot start without local input.

The record holds the Wi-Fi password and one OpenAI or Google key in plain form. Never print,
log or commit it. The robot reads it from the last sector of its OTA1 slot.
"""

import hashlib
import struct
import zlib

SECTOR = 4096
SLOT_OFFSET, SLOT_BYTES = 0x510000, 5_177_344
ADDRESS = SLOT_OFFSET + SLOT_BYTES - SECTOR
# The second one hears the question and speaks the answer in one connection.
SPEECH_MODELS = {"gpt-realtime-2.1-mini": 1, "gemini-4-live": 2}
PAID_VOICE, FOLLOW_UP = 1, 2


def build_sector(
    *,
    mac: bytes,
    ssid: bytes,
    password: str,
    api_key: str,
    speech_model: str,
    paid_voice: bool,
    follow_up: bool,
    turns_per_minute: int,
) -> bytes:
    """Refuse what the robot would refuse. Errors never contain the values."""
    name, secret, key = ssid, password.encode(), api_key.encode()
    if len(mac) != 6 or not any(mac):
        raise ValueError("the board address is missing")
    if not 1 <= len(name) <= 32 or any(b < 0x20 or b == 0x7F for b in name):
        raise ValueError("the Wi-Fi name must be 1 to 32 bytes without control characters")
    if not 8 <= len(secret) <= 64 or any(not 0x20 <= b <= 0x7E for b in secret):
        raise ValueError("the Wi-Fi password must be 8 to 64 printable ASCII characters")
    if len(secret) == 64 and not all(c in "0123456789abcdefABCDEF" for c in password):
        raise ValueError("a 64-character Wi-Fi key must be hexadecimal")
    if not 16 <= len(key) <= 220 or any(not 0x21 <= b <= 0x7E for b in key):
        raise ValueError("the API key format is not usable")
    if not 2 <= turns_per_minute <= 6:
        raise ValueError("turns per minute must be 2 to 6")
    flags = PAID_VOICE * paid_voice | FOLLOW_UP * follow_up
    body = b"SCPV" + struct.pack(
        "<8B",
        1,
        flags,
        SPEECH_MODELS[speech_model],
        turns_per_minute,
        len(name),
        len(secret),
        len(key),
        0,
    )
    body += hashlib.sha256(mac).digest() + name + secret + key
    return (body + struct.pack("<I", zlib.crc32(body))).ljust(SECTOR, b"\xff")
