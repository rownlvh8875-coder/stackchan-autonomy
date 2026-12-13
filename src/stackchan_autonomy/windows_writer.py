"""Serialize cooperating Windows writers before they compete for SQLite's lock."""

import ctypes
import hashlib
import os
import time
from contextlib import contextmanager
from ctypes import wintypes
from pathlib import Path

_kernel = ctypes.WinDLL("kernel32", use_last_error=True)
_create = _kernel.CreateMutexW
_create.argtypes = (wintypes.LPVOID, wintypes.BOOL, wintypes.LPCWSTR)
_create.restype = wintypes.HANDLE
_wait = _kernel.WaitForSingleObject
_wait.argtypes = (wintypes.HANDLE, wintypes.DWORD)
_wait.restype = wintypes.DWORD
_release = _kernel.ReleaseMutex
_release.argtypes = (wintypes.HANDLE,)
_release.restype = wintypes.BOOL
_close = _kernel.CloseHandle
_close.argtypes = (wintypes.HANDLE,)
_close.restype = wintypes.BOOL

_ACQUIRED = 0
_ABANDONED = 0x80
_TIMEOUT = 0x102


@contextmanager
def writer_slot(path: Path, budget_ms: int):
    """Hold through close. SQLite still checks ownership and serializes other clients."""
    key = hashlib.sha256(os.fsencode(os.path.normcase(path))).hexdigest()
    handle = _create(None, False, "Local\\StackChanSQLite-" + key)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        start = time.monotonic_ns()
        status = _wait(handle, budget_ms)
        if status == _TIMEOUT:
            raise TimeoutError
        if status not in (_ACQUIRED, _ABANDONED):
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            # An abandoned wait also confers mutex ownership. Release it, but
            # fail this operation closed rather than assuming a clean handoff.
            if status == _ABANDONED:
                raise OSError("abandoned writer")
            # SQLite takes whole milliseconds. Round the remaining time down.
            elapsed_ns = time.monotonic_ns() - start
            remaining = (budget_ms * 1_000_000 - elapsed_ns) // 1_000_000
            if remaining <= 0:
                raise TimeoutError
            yield remaining
        finally:
            if not _release(handle):
                raise ctypes.WinError(ctypes.get_last_error())
    finally:
        if not _close(handle):
            raise ctypes.WinError(ctypes.get_last_error())
