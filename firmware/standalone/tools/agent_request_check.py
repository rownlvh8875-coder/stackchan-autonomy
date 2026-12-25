"""Send the robot's exact GPT agent request once from the PC, before installation.

One run makes one paid Responses request (plus any hosted web search fee).
The key is read from the environment or an env file and is never printed.
"""

import argparse
import json
import os
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

URL = "https://api.openai.com/v1/responses"
FIXTURE = Path(__file__).resolve().parents[1] / "fixtures" / "agent_request.json"
MAX_REPLY_BYTES = 256 * 1024  # Same bound as the robot.
ACTIONS = {"none", "remember", "forget", "forget_all"}
FACES = {"neutral", "happy", "sad", "surprised", "thinking"}
TIMERS = {"none", "set", "cancel"}


def build_request(question: str, now: str | None = None) -> bytes:
    if not 0 < len(question) <= 500 or not question.isprintable():
        raise ValueError("the question must be 1 to 500 printable characters")
    body = json.loads(FIXTURE.read_text(encoding="utf-8"))
    body["input"][-1]["content"] = question
    if now:
        body["instructions"] = body["instructions"].replace("2026-12-24 목요일 13:38", now)
    return json.dumps(body, ensure_ascii=False).encode()


def check_reply(raw: bytes) -> dict:
    """Mirror the robot's acceptance rules for the reply."""
    if len(raw) > MAX_REPLY_BYTES:
        raise ValueError("reply is larger than the robot accepts")
    reply = json.loads(raw)
    if reply.get("status") != "completed" or reply.get("error") or reply.get("incomplete_details"):
        raise ValueError("the response did not complete")
    searches, messages = 0, []
    for item in reply["output"]:
        if item["type"] == "web_search_call":
            searches += 1
        elif item["type"] == "message":
            if item.get("phase") != "commentary":
                messages.append(item)
        elif item["type"] != "reasoning":
            raise ValueError(f"unexpected output item: {item['type']}")
    if len(messages) != 1 or any(p["type"] != "output_text" for p in messages[0]["content"]):
        raise ValueError("expected one final text message")
    turn = json.loads("".join(part["text"] for part in messages[0]["content"]))
    memory, timer = turn["memory"], turn["timer"]
    if (
        not isinstance(turn["speech"], str)
        or not turn["speech"].strip()
        or memory["action"] not in ACTIONS
        or not isinstance(memory["text"], str)
        or not isinstance(memory["number"], int)
        or turn["face"] not in FACES
        or timer["action"] not in TIMERS
        or not isinstance(timer["seconds"], int)
        or type(turn["volume"]) is not int
        or not 0 <= turn["volume"] <= 10
        or not isinstance(turn["end_conversation"], bool)
    ):
        raise ValueError("the structured answer does not match the robot's schema")
    usage = reply.get("usage") or {}
    return {
        "speech": turn["speech"],
        "speech_chars": len(turn["speech"]),
        "memory_action": memory["action"],
        "face": turn["face"],
        "timer": [timer["action"], timer["seconds"]],
        "volume": turn["volume"],
        "web_searches": searches,
        "reply_bytes": len(raw),
        "input_tokens": usage.get("input_tokens"),
        "output_tokens": usage.get("output_tokens"),
    }


def read_key(env_file: Path | None) -> str:
    key = os.environ.get("OPENAI_API_KEY", "")
    if env_file is not None:
        for line in env_file.read_text(encoding="utf-8-sig").splitlines():
            name, _, value = line.partition("=")
            if name.strip() == "OPENAI_API_KEY":
                key = value.strip().strip("\"'")
    if len(key) < 16 or not key.isascii() or not key.isprintable() or " " in key:
        raise ValueError("OPENAI_API_KEY is missing or malformed")
    return key


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("question")
    parser.add_argument("--env-file", type=Path)
    args = parser.parse_args()
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
    korea = time.gmtime(time.time() + 9 * 3600)
    now = time.strftime("%Y-%m-%d ", korea) + "월화수목금토일"[korea.tm_wday]
    now += time.strftime("요일 %H:%M", korea)
    try:
        request = urllib.request.Request(
            URL,
            data=build_request(args.question, now),
            headers={
                "Authorization": f"Bearer {read_key(args.env_file)}",
                "Content-Type": "application/json",
            },
        )
        started = time.monotonic()
        with urllib.request.urlopen(request, timeout=60) as response:
            raw = response.read(MAX_REPLY_BYTES + 1)
        elapsed = time.monotonic() - started
        result = check_reply(raw)
    except urllib.error.HTTPError as error:
        detail = json.loads(error.read(65536) or b"{}").get("error") or {}
        print(f"AGENT_REQUEST_REJECTED http={error.code} code={detail.get('code')}")
        print(f"param={detail.get('param')} message={detail.get('message')}")
        return 2
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f"AGENT_REQUEST_FAILED {type(error).__name__}: {error}")
        return 2
    result["seconds"] = round(elapsed, 1)
    result["within_robot_deadline"] = elapsed < 30
    print(json.dumps(result, ensure_ascii=False, indent=2))
    print("AGENT_REQUEST_OK" if elapsed < 30 else "AGENT_REQUEST_TOO_SLOW")
    return 0 if elapsed < 30 else 3


if __name__ == "__main__":
    raise SystemExit(main())
