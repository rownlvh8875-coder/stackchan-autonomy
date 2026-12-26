"""Try the installed robot, or install and then try it. Asks before anything is written.

usage: check.py talk[:quiet,over,...] | install[:quiet,over,...] | watch:HOURS | wake | probe
The part after the colon goes to robot_talk.py. Without an argument, mode.txt is used.
"""

import subprocess
import sys
from pathlib import Path

import phase1
import phase3

HERE = Path(__file__).parent


def words() -> tuple[str, list[str]]:
    saved = HERE / "mode.txt"
    text = sys.argv[1] if len(sys.argv) > 1 else saved.read_text().strip() if saved.exists() else ""
    mode, _, rest = (text or "talk").partition(":")
    return mode, [part for part in rest.split(",") if part]


def tool(name, *args) -> int:
    return subprocess.call([str(phase1.ops_python()), str(HERE / name), *args])


def main() -> int:
    mode, parts = words()
    if mode == "talk":
        return tool("robot_talk.py", phase3.PORT, *parts)
    if mode == "watch":
        return tool("robot_watch.py", phase3.PORT, *(parts or ["4"]))
    if mode == "wake":
        return tool("wake_trial.py", phase3.PORT)
    if mode == "probe":
        return tool("live_probe.py")
    if mode != "install":
        print(__doc__)
        return 2
    # The questions and the checks of phase3 stay. Only the talk at the end is longer.
    phase3.start_and_talk = lambda python: (
        subprocess.call([str(python), str(HERE / "robot_talk.py"), phase3.PORT, *parts]) == 0
    )
    sys.argv = ["phase3.py", "install"]
    phase3.main()
    return 0


if __name__ == "__main__":
    sys.exit(main())
