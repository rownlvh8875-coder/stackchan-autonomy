"""Read explicitly selected local SCPS inputs without exporting profiles."""

from __future__ import annotations

import ctypes
import sys
import time
import xml.etree.ElementTree as ET
from pathlib import Path

from scps_reference import validate_api_key, validate_wifi_credentials

_WLAN_CONNECTED = 1
_WLAN_CURRENT_CONNECTION = 7
_WLAN_PROFILE_GET_PLAINTEXT_KEY = 4
_PROFILE_NS = {"w": "http://www.microsoft.com/networking/WLAN/profile/v1"}
_Guid = ctypes.c_uint32 * 4


class _Interface(ctypes.Structure):
    _fields_ = [
        ("guid", _Guid),
        ("description", ctypes.c_wchar * 256),
        ("state", ctypes.c_uint32),
    ]


class _ConnectionPrefix(ctypes.Structure):
    """WLAN_CONNECTION_ATTRIBUTES through wlanAssociationAttributes.dot11Ssid."""

    _fields_ = [
        ("state", ctypes.c_uint32),
        ("mode", ctypes.c_uint32),
        ("profile_name", ctypes.c_wchar * 256),
        ("ssid_size", ctypes.c_uint32),
        ("ssid", ctypes.c_ubyte * 32),
    ]


class _Bss(ctypes.Structure):
    """WLAN_BSS_ENTRY. Only the name, strength and center frequency are read."""

    _fields_ = [
        ("ssid_size", ctypes.c_uint32),
        ("ssid", ctypes.c_ubyte * 32),
        ("phy_id", ctypes.c_uint32),
        ("bssid", ctypes.c_ubyte * 6),
        ("bss_type", ctypes.c_uint32),
        ("phy_type", ctypes.c_uint32),
        ("rssi", ctypes.c_int32),
        ("quality", ctypes.c_uint32),
        ("in_domain", ctypes.c_ubyte),
        ("beacon", ctypes.c_uint16),
        ("timestamp", ctypes.c_uint64),
        ("host_timestamp", ctypes.c_uint64),
        ("capability", ctypes.c_uint16),
        ("frequency_khz", ctypes.c_uint32),
        ("rate_count", ctypes.c_uint32),
        ("rates", ctypes.c_uint16 * 126),
        ("ie_offset", ctypes.c_uint32),
        ("ie_size", ctypes.c_uint32),
    ]


def load_openai_key(path: Path, name: str = "OPENAI_API_KEY") -> str | None:
    try:
        from dotenv import dotenv_values

        with path.open(encoding="utf-8-sig") as config:
            key = dotenv_values(stream=config, interpolate=False).get(name)
        if key is not None:
            validate_api_key(key)
        return key
    except (ImportError, OSError, ValueError):
        return None


def parse_wlan_key(ssid: bytes, profile_xml: str) -> tuple[bytes, str] | None:
    try:
        profile = ET.fromstring(profile_xml)
    except ET.ParseError:
        return None
    security = profile.find("w:MSM/w:security", _PROFILE_NS)
    if security is None:
        return None
    auth = security.findtext("w:authEncryption/w:authentication", namespaces=_PROFILE_NS)
    one_x = security.findtext("w:authEncryption/w:useOneX", namespaces=_PROFILE_NS)
    protected = security.findtext("w:sharedKey/w:protected", namespaces=_PROFILE_NS)
    password = security.findtext("w:sharedKey/w:keyMaterial", namespaces=_PROFILE_NS)
    if (
        auth not in {"WPA2PSK", "WPA3SAE"}
        or one_x == "true"
        or protected != "false"
        or not password
    ):
        return None
    try:
        validate_wifi_credentials(ssid, password)
    except ValueError:
        return None
    return ssid, password


def _connected_profile(*, reveal_key: bool) -> tuple[bytes, str] | None:
    if sys.platform != "win32":
        return None
    wlan = ctypes.WinDLL("wlanapi.dll", winmode=0x800)  # LOAD_LIBRARY_SEARCH_SYSTEM32
    byref = ctypes.byref
    version, handle = ctypes.c_uint32(), ctypes.c_void_p()
    if wlan.WlanOpenHandle(2, None, byref(version), byref(handle)) != 0:
        return None
    try:
        interfaces = ctypes.c_void_p()
        if wlan.WlanEnumInterfaces(handle, None, byref(interfaces)) != 0 or not interfaces.value:
            return None
        try:
            count = ctypes.c_uint32.from_address(interfaces.value).value
            # WLAN_INTERFACE_INFO_LIST has two DWORDs before the inline array.
            items = (_Interface * count).from_address(interfaces.value + 8)
            connected = [item for item in items if item.state == _WLAN_CONNECTED]
            if len(connected) != 1:
                return None
            guid = _Guid.from_buffer_copy(connected[0].guid)
        finally:
            wlan.WlanFreeMemory(interfaces)

        size, data = ctypes.c_uint32(), ctypes.c_void_p()
        if (
            wlan.WlanQueryInterface(
                handle, byref(guid), _WLAN_CURRENT_CONNECTION, None, byref(size), byref(data), None
            )
            != 0
            or not data.value
        ):
            return None
        try:
            if size.value < ctypes.sizeof(_ConnectionPrefix):
                return None
            current = _ConnectionPrefix.from_address(data.value)
            if current.state != _WLAN_CONNECTED or not 1 <= current.ssid_size <= 32:
                return None
            name = current.profile_name
            ssid = bytes(current.ssid[: current.ssid_size])
            if not name:
                return None
        finally:
            wlan.WlanFreeMemory(data)

        xml = ctypes.c_void_p()
        flags = ctypes.c_uint32(_WLAN_PROFILE_GET_PLAINTEXT_KEY if reveal_key else 0)
        if (
            wlan.WlanGetProfile(
                handle, byref(guid), ctypes.c_wchar_p(name), None, byref(xml), byref(flags), None
            )
            != 0
            or not xml.value
        ):
            return None
        try:
            return ssid, ctypes.wstring_at(xml.value)
        finally:
            wlan.WlanFreeMemory(xml)
    finally:
        wlan.WlanCloseHandle(handle, None)


def load_connected_wifi() -> tuple[bytes, str] | None:
    try:
        profile = _connected_profile(reveal_key=True)
    except OSError:
        return None
    return parse_wlan_key(*profile) if profile is not None else None


def rank_24ghz(found: list[tuple[bytes, int, int]], connected: bytes | None) -> list[bytes]:
    """Names seen on 2.4 GHz: the connected one first, then the strongest."""
    best: dict[bytes, int] = {}
    for ssid, khz, rssi in found:
        if ssid and 2_400_000 <= khz < 2_500_000:
            best[ssid] = max(rssi, best.get(ssid, -200))
    return sorted(best, key=lambda ssid: (ssid != connected, -best[ssid]))


def _nearby(wlan, handle, guid) -> list[tuple[bytes, int, int]] | None:
    data = ctypes.c_void_p()
    # Any BSS type, secured networks only.
    code = wlan.WlanGetNetworkBssList(
        handle, ctypes.byref(guid), None, 3, 1, None, ctypes.byref(data)
    )
    if code != 0 or not data.value:
        return None  # Windows may withhold the list without location permission.
    try:
        count = ctypes.c_uint32.from_address(data.value + 4).value
        entries = (_Bss * count).from_address(data.value + 8)
        return [(bytes(e.ssid[: min(e.ssid_size, 32)]), e.frequency_khz, e.rssi) for e in entries]
    finally:
        wlan.WlanFreeMemory(data)


def _profile_xml(wlan, handle, guid, name: str) -> str | None:
    xml, flags = ctypes.c_void_p(), ctypes.c_uint32(_WLAN_PROFILE_GET_PLAINTEXT_KEY)
    code = wlan.WlanGetProfile(
        handle,
        ctypes.byref(guid),
        ctypes.c_wchar_p(name),
        None,
        ctypes.byref(xml),
        ctypes.byref(flags),
        None,
    )
    if code != 0 or not xml.value:
        return None
    try:
        return ctypes.wstring_at(xml.value)
    finally:
        wlan.WlanFreeMemory(xml)


def load_24ghz_wifi(scan_seconds: float = 4.0) -> list[tuple[bytes, str]] | None:
    """Saved networks that are now visible on 2.4 GHz, best first.

    None means Windows did not provide the nearby list, so the band is unknown.
    """
    if sys.platform != "win32":
        return None
    connected = _connected_profile(reveal_key=False)
    wlan = ctypes.WinDLL("wlanapi.dll", winmode=0x800)
    version, handle, items = ctypes.c_uint32(), ctypes.c_void_p(), ctypes.c_void_p()
    if wlan.WlanOpenHandle(2, None, ctypes.byref(version), ctypes.byref(handle)) != 0:
        return None
    try:
        if wlan.WlanEnumInterfaces(handle, None, ctypes.byref(items)) != 0 or not items.value:
            return None
        try:
            count = ctypes.c_uint32.from_address(items.value).value
            listed = (_Interface * count).from_address(items.value + 8)
            guids = [_Guid.from_buffer_copy(item.guid) for item in listed]
        finally:
            wlan.WlanFreeMemory(items)
        for guid in guids:
            wlan.WlanScan(handle, ctypes.byref(guid), None, None, None)
        time.sleep(scan_seconds)
        lists = [(guid, _nearby(wlan, handle, guid)) for guid in guids]
        if all(found is None for _, found in lists):
            return None
        usable = []
        for guid, found in lists:
            for ssid in rank_24ghz(found or [], connected[0] if connected else None):
                try:
                    xml = _profile_xml(wlan, handle, guid, ssid.decode())
                except UnicodeDecodeError:
                    continue
                wifi = parse_wlan_key(ssid, xml) if xml else None
                if wifi and wifi not in usable:
                    usable.append(wifi)
        return usable
    finally:
        wlan.WlanCloseHandle(handle, None)
