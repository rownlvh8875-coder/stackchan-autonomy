"""Talk to the installed robot through the laptop speaker, using Windows voices.

Uses no microphone and no network. The robot's own answer costs one paid turn.
"""

import base64
import json
import subprocess
import time
import wave
from array import array

# File name, language, text. The wake word is the robot's built-in English one.
LINES = (
    ("wake.wav", "en-US", "Hi, Stack Chan"),
    ("question.wav", "ko-KR", "일 더하기 일은 뭐야?"),
)
MAX_CALLS, REPLY_WAIT_S, LISTEN_FIRST_S = 6, 12, 20

SCRIPT = """
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Speech
$items = ConvertFrom-Json -InputObject ([System.Text.Encoding]::UTF8.GetString(
    [System.Convert]::FromBase64String('{data}')))
foreach ($item in $items) {{
    $voice = New-Object System.Speech.Synthesis.SpeechSynthesizer
    $found = $voice.GetInstalledVoices() | Where-Object {{
        $_.Enabled -and $_.VoiceInfo.Culture.Name -eq $item.culture }} | Select-Object -First 1
    if (-not $found) {{ exit 3 }}
    $voice.SelectVoice($found.VoiceInfo.Name)
    $voice.Volume = 100
    $voice.Rate = [int]$item.rate
    $voice.SetOutputToWaveFile([string]$item.path)
    $voice.Speak([string]$item.text)
    $voice.Dispose()
}}
"""


def louder(path) -> None:
    """Bring every 20 ms toward one strong level, so soft syllables carry too."""
    with wave.open(str(path)) as f:
        settings, samples = f.getparams(), array("h", f.readframes(f.getnframes()))
    size, gain = settings.framerate // 50, 1.0
    for at in range(0, len(samples), size):
        block = samples[at : at + size]
        level = (sum(v * v for v in block) / len(block)) ** 0.5
        gain += ((min(9000 / level, 6.0) if level > 60 else 1.0) - gain) / 2
        for i, v in enumerate(block, at):
            samples[i] = max(-31000, min(31000, int(v * gain)))
    with wave.open(str(path), "wb") as f:
        f.setparams(settings)
        f.writeframes(samples.tobytes())


def make_lines(folder, run=subprocess.run) -> bool:
    items = [
        {"path": str(folder / name), "culture": culture, "text": text, "rate": -1}
        for name, culture, text in LINES
    ]
    data = base64.b64encode(json.dumps(items, ensure_ascii=False).encode()).decode()
    command = base64.b64encode(SCRIPT.format(data=data).encode("utf-16-le")).decode()
    done = run(
        ["powershell", "-NoProfile", "-NonInteractive", "-EncodedCommand", command],
        capture_output=True,
        timeout=60,
    )
    if done.returncode != 0 or not all((folder / name).is_file() for name, *_ in LINES):
        return False
    for name, *_ in LINES:
        louder(folder / name)
    return True


class SpeechCheck:
    """Drive one conversation from the robot's reported states."""

    def __init__(self, play, clock=time.monotonic):
        self.play, self.clock = play, clock
        # "answered_twice", "answered" (first only), "no_wake" or "no_answer"
        self.result = None
        self.calls = self.answers = 0
        self.asked_again = False
        self.state, self.since, self.heard = None, clock(), False
        self.recorded = False

    def on_state(self, state: str) -> None:
        if state == self.state:
            return
        self.state, self.since = state, self.clock()
        if self.result:
            return
        if state == "question" and not self.answers:
            self.heard = True
            self.play("question.wav")
        elif state == "returning" and self.heard:
            # The robot also returns when nobody spoke during follow-up listening.
            if not self.answers or self.recorded:
                self.answers += 1
            self.recorded = False
            if self.answers == 2:
                self.result = "answered_twice"
        elif state == "recording":
            self.recorded = True
        elif state == "follow_up" and self.answers == 1 and not self.asked_again:
            self.asked_again = True  # Once, without calling the robot first.
            self.play("question.wav")
        elif self.answers and state in ("listening", "turn_failed"):
            self.result = "answered"

    def tick(self) -> None:
        """Call often. Listening must stay stable before the first call."""
        if self.result or self.state != "listening":
            return
        wait = LISTEN_FIRST_S if self.calls == 0 else REPLY_WAIT_S
        if self.clock() - self.since < wait:
            return
        if self.calls == MAX_CALLS:
            self.result = "no_answer" if self.heard else "no_wake"
            return
        self.calls += 1
        self.since = self.clock()
        self.play("wake.wav")
