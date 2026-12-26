"""Try the talk-over detector on a computer: does the robot interrupt itself, and does it
notice somebody else?

usage: echo_sim.py FOLDER [core folder]
FOLDER holds speech as WAV files, for example .local/agent/talk after robot_talk.py ran.
Needs numpy, scipy and g++. The room, the loudspeaker and its distortion are made up, so
good numbers here are no proof: the robot decides. What this found on 2026-12-26: when an
answer starts some samples off the last one, the old detector took its own echo for a voice.
"""

import subprocess
import sys
import tempfile
import wave
from pathlib import Path

import numpy as np
from scipy.signal import butter, fftconvolve, resample_poly, sosfilt

RATE, HERE = 24000, Path(__file__).parent
ROBOT_LEVEL, ASKER = 1800, 350  # At the microphone while the robot speaks.
random = np.random.default_rng(3)


def load(path):
    with wave.open(str(path)) as f:
        rate, sound = f.getframerate(), np.frombuffer(f.readframes(f.getnframes()), np.int16)
    sound = resample_poly(sound.astype(float), RATE, rate)
    loud = np.abs(sound) > 300
    return sound / np.sqrt((sound[loud] ** 2).mean()) if loud.any() else sound


def room(seconds, delay_ms, seed):
    n = int(seconds * RATE)
    way = np.random.default_rng(seed).standard_normal(n) * 10 ** (-3 * np.arange(n) / n) * 0.03
    way[:30] = 0
    way[int(delay_ms * RATE / 1000)] += 1
    return way


def answer(speech, seconds, pauses, shift=0, other=None, level_db=0.0):
    """Two channels, microphone and loudspeaker. `other` starts to speak after 2 s."""
    size, at = seconds * RATE, random.integers(0, len(speech) - seconds * RATE)
    robot = speech[at : at + size].copy()
    if pauses:
        parts, i = [], 0
        while i < size:
            long = random.integers(RATE // 4, 2 * RATE)
            parts += [robot[i : i + long], np.zeros(random.integers(RATE // 5, RATE))]
            i += long
        robot = np.concatenate(parts)[:size]
    played = sosfilt(butter(2, [350, 7000], "band", fs=RATE, output="sos"), robot)
    played = np.tanh(played / 2) * 2
    mic = fftconvolve(played, room(0.4, 1, 5))[:size] * ROBOT_LEVEL + random.normal(0, 8, size)
    mic = np.roll(mic, 20 + shift)
    if other is not None:
        voice = fftconvolve(other, room(0.4, 4, 14))[: size - 2 * RATE]
        mic[2 * RATE : 2 * RATE + len(voice)] += voice * ROBOT_LEVEL * 10 ** (level_db / 20)
    both = np.clip(np.stack([mic, robot * 4000], 1), -32768, 32767).astype(np.int16)
    blocks = size // 240
    return np.int32(blocks).tobytes() + both[: blocks * 240].tobytes()


def run(program, answers, asker=ASKER):
    done = subprocess.run(
        [program, str(asker)], input=b"".join(answers), stdout=subprocess.PIPE, check=True
    )
    return [int(line.split()[0]) for line in done.stdout.decode().splitlines()][1:]


def main():
    folder = Path(sys.argv[1])
    core = Path(sys.argv[2]) if len(sys.argv) > 2 else HERE.parents[1] / "core"
    lines = [load(p) for p in sorted(folder.glob("*.wav"))]
    speech = np.concatenate(lines)
    speech = np.concatenate([speech] * (1 + 12 * RATE // len(speech)))
    others = [line for line in lines if len(line) > RATE // 2]
    with tempfile.TemporaryDirectory() as made:
        program = str(Path(made) / "echo_sim")
        subprocess.run(
            ["g++", "-std=c++20", "-O2", f"-I{core}", str(HERE / "echo_sim.cpp"), "-o", program],
            check=True,
        )
        for shift in (0, 2, 4, 8):  # Samples by which one answer may differ from the last.
            made_up = [answer(speech, 10, False)] + [
                answer(speech, 6, k % 2 == 1, int(random.integers(-shift, shift + 1)))
                for k in range(60)
            ]
            wrong = [block * 10 for block in run(program, made_up) if block >= 0]
            print(f"nobody speaks, +-{shift} samples: stopped {len(wrong)}/60 at {wrong} ms")
        for level_db in (0, -6, -12):
            made_up = [answer(speech, 10, False)] + [
                answer(speech, 6, True, 0, others[k % len(others)], level_db) for k in range(36)
            ]
            asker = ASKER * 10 ** ((level_db + 12) / 20)
            late = [block * 10 - 2000 for block in run(program, made_up, asker) if block >= 200]
            middle = f"{int(np.median(late))} ms" if late else "-"
            print(f"a voice {level_db} dB against the robot: noticed {len(late)}/36, {middle}")


if __name__ == "__main__":
    main()
