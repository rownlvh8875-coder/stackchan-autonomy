"""Print bench/talk.json, as robot_talk.py wrote it. usage: show_talk.py [file]"""

import json
import sys
from pathlib import Path

path = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).parent / "bench/talk.json"
arrival = None
for at, what, *rest in json.loads(path.read_text("utf-8")):
    v = (rest[0] if what == "turn" else str(what)).split()
    if what == "turn":  # TurnTrace::Part in core/turn_trace.hpp, by position.
        print(
            f"{at}   turn {v[18]} stage {v[0]} asked_again {v[2]} question {v[5]} ms level {v[19]}"
            f" signal -{v[15]} router {v[24]}/{v[23]} {v[25]} ms sent_late {v[17]}"
            f" pause {v[52]} wait {v[53]} gaps {v[54]}"
        )
    elif v[0] == "K151_OVER_V1":  # OverTrace::Part in core/over_trace.hpp.
        left = [int(x) - 100 for x in v[10:18]]
        print(
            f"{at}   ear answer {v[1]} blocks {v[3]} fired {v[4]} most {v[5]}/{v[6]}"
            f" mic {v[7]} speaker {v[8]} slowest {v[9]} us left {left} dB rest/speaker {v[18:]}"
        )
    elif v[0] == "K151_OPEN_V1":  # OpenTrace: 16 opening levels, then how the answer came.
        if len(v) >= 24 and v[17:24] != arrival:
            arrival = v[17:24]
            sound, took, waited, read, worked, size, count = map(int, arrival)
            print(
                f"{at}   arrived {sound} ms of sound in {took} ms, waited {waited // 1000}"
                f" read {read // 1000} worked {worked // 1000} ms, {size // 1024} KiB in {count}"
            )
    elif v[0] != "K151_FIRST_V1":
        print(at, what, *rest)
