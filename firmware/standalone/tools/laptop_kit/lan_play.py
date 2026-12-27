"""Queue authenticated mono PCM in memory on the Windows default output."""

import ctypes as ct
import time
from collections import deque

U32 = ct.c_uint32
U16 = ct.c_uint16
PTR = ct.c_void_p


class Format(ct.Structure):
    _pack_ = 1
    _fields_ = [
        ("tag", U16),
        ("channels", U16),
        ("rate", U32),
        ("bytes_sec", U32),
        ("align", U16),
        ("bits", U16),
        ("extra", U16),
    ]


class Header(ct.Structure):
    _fields_ = [
        ("data", PTR),
        ("size", U32),
        ("recorded", U32),
        ("user", PTR),
        ("flags", U32),
        ("loops", U32),
        ("next", PTR),
        ("reserved", PTR),
    ]


class Playback:
    """One short answer. No output device or system volume changes."""

    def __init__(self, rate, driver=None):
        self.rate = rate
        self.driver = driver or ct.WinDLL("winmm")
        self.handle = PTR()
        self.queue = deque()
        self.pending = bytearray()
        self.started = False

    def __enter__(self):
        fmt = Format(1, 1, self.rate, self.rate * 2, 2, 16, 0)
        if self.driver.waveOutOpen(
            ct.byref(self.handle), U32(0xFFFFFFFF), ct.byref(fmt), PTR(), PTR(), 0
        ):
            raise ValueError("노트북 스피커를 열 수 없습니다.")
        return self

    def _release(self):
        while self.queue and self.queue[0][0].flags & 1:
            header = self.queue[0][0]
            if self.driver.waveOutUnprepareHeader(self.handle, ct.byref(header), ct.sizeof(header)):
                raise ValueError("재생 장치가 응답하지 않습니다.")
            self.queue.popleft()

    def push(self, pcm):
        self.pending.extend(pcm)
        # Short pre-roll to absorb ordinary packet jitter. Do not wait for the full answer.
        if self.started or len(self.pending) >= self.rate * 2 * 120 // 1000:
            self._submit()

    def _submit(self):
        if not self.pending:
            return
        self._release()
        data = ct.create_string_buffer(bytes(self.pending))
        header = Header(ct.addressof(data), len(self.pending))
        ref = ct.byref(header)
        size = ct.sizeof(header)
        if self.driver.waveOutPrepareHeader(self.handle, ref, size):
            raise ValueError("음성 재생 준비에 실패했습니다.")
        if self.driver.waveOutWrite(self.handle, ref, size):
            self.driver.waveOutUnprepareHeader(self.handle, ref, size)
            raise ValueError("음성 재생을 시작할 수 없습니다.")
        self.queue.append((header, data))
        self.started = True
        self.pending.clear()

    def __exit__(self, exc_type, exc, tb):
        try:
            if exc_type is None:
                self._submit()
                deadline = time.monotonic() + 20
                while self.queue and time.monotonic() < deadline:
                    self._release()
                    if self.queue:
                        time.sleep(0.01)
                if self.queue:
                    raise ValueError("음성 재생 대기 시간이 초과됐습니다.")
        finally:
            if self.queue:
                self.driver.waveOutReset(self.handle)
                for header, _ in self.queue:
                    self.driver.waveOutUnprepareHeader(
                        self.handle, ct.byref(header), ct.sizeof(header)
                    )
                self.queue.clear()
            self.driver.waveOutClose(self.handle)
