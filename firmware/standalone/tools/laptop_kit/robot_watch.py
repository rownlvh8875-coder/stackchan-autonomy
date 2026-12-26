"""Write down the robot's own number lines for some hours. Silent, no microphone, nothing sent.

usage: robot_watch.py PORT HOURS
"""

import re
import sys
import time
from pathlib import Path

HERE = Path(__file__).parent
sys.path[:0] = [str(HERE), str(HERE / "src/firmware/standalone/tools")]
from run_report import windows_port  # noqa: E402

opener, port, buf, last, seen = windows_port(sys.argv[1]), None, b"", None, 0.0
end = time.monotonic() + float(sys.argv[2]) * 3600
with open(HERE / "robot-watch.txt", "a", encoding="ascii", errors="replace") as out:

    def note(t):
        out.write(time.strftime("%d %H:%M:%S ") + t + "\n")
        out.flush()

    note("start")
    while time.monotonic() < end:
        try:
            if port is None:
                port = opener()
                time.sleep(0.5)
                seen = time.monotonic()
                continue
            got = port.read(256)
            buf = (buf + got)[-4000:]
            if got:
                seen = time.monotonic()
            elif time.monotonic() - seen > 20:
                raise OSError
        except OSError:
            note("no answer over USB")
            port and port.close()
            port = None
            time.sleep(3)
            continue
        while b"\n" in buf:
            line, _, buf = buf.partition(b"\n")
            t = line.decode("ascii", "replace").strip()
            if t.startswith("K151_TURN"):
                t = " ".join(t.split()[:7] + t.split()[14:15] + ["n"] + t.split()[19:20])
            if re.match(r"K151_(RUN|NAME|END|TURN|OVER|LOOK)|rst:", t) and t not in (
                last,
                globals().get("turn"),
            ):
                if t.startswith("K151_TURN"):
                    turn = t
                else:
                    last = t
                note(t)
    note("end")
