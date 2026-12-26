"""Ask Gemini Live from this laptop what it does, without the robot. Silent.

Reads bench/plan-live-probe.json, writes bench/live-probe.json. Never prints or stores the
key. A plan is a list of cases:
  {"name": "x", "setup": <output of live_setup_dump>, "steps": [[{"begin": 1},
   {"wav": "talk/see.wav", "rates": [8000]}, {"end": 1}, {"wait": 12}]]}
"text" asks in writing, "sleep" waits, "look": "parts" with "image" (base64 JPEG) answers a
request for a picture, "ignore_first" drops function calls as the robot does when a question
goes on.
"""

import array
import asyncio
import base64
import json
import time
import wave
from pathlib import Path

import websockets
from dotenv import dotenv_values

HERE = Path(__file__).parent
KEY = dotenv_values(HERE.parents[1] / ".env", interpolate=False).get("GEMINI_API_KEY")
URL = "wss://generativelanguage.googleapis.com/ws/google.ai.generativelanguage.%s.GenerativeService.BidiGenerateContent"
plan = json.loads((HERE / "bench/plan-live-probe.json").read_text("utf-8"))
out = HERE / "bench/live-probe.json"
log = []


def save():
    out.write_text(json.dumps(log, ensure_ascii=False, indent=0), "utf-8")


def pcm(name):
    with wave.open(str(HERE / name)) as w:
        data, r = w.readframes(w.getnframes()), w.getframerate()
    a = array.array("h", data)
    n = int(len(a) * 16000 / r)
    b = array.array("h", bytes(2 * n))
    for i in range(n):
        x = i * r / 16000
        k = int(x)
        f = x - k
        b[i] = int(a[k] * (1 - f) + a[min(k + 1, len(a) - 1)] * f)
    return b.tobytes()


async def session(case):
    row = {"case": case["name"], "steps": []}
    log.append(row)
    t0 = time.monotonic()
    try:
        async with websockets.connect(
            URL % case.get("api", "v1beta"),
            additional_headers={"x-goog-api-key": KEY},
            max_size=None,
            compression=None,
        ) as ws:
            await ws.send(json.dumps(case["setup"], ensure_ascii=False))
            await asyncio.wait_for(ws.recv(), 15)
            row["setup"] = round(time.monotonic() - t0, 2)
            save()
            events = []
            ended = asyncio.Event()
            start = [time.monotonic()]
            called = [False]

            def mark(what):
                events.append([round(time.monotonic() - start[0], 2), what])

            async def reader():
                async for raw in ws:
                    m = json.loads(raw)
                    c = m.get("serverContent", {})
                    e = {}
                    n = sum(
                        len(base64.b64decode(p["inlineData"]["data"]))
                        for p in c.get("modelTurn", {}).get("parts", [])
                        if "inlineData" in p
                    )
                    if n:
                        e["audio_ms"] = n // 48
                    for k, s in (("inputTranscription", "heard"), ("outputTranscription", "said")):
                        if k in c:
                            e[s] = c[k].get("text", "")
                    for k in ("interrupted", "generationComplete", "turnComplete"):
                        if c.get(k):
                            e[k] = 1
                    for k in m:
                        if k not in ("serverContent", "usageMetadata"):
                            e[k] = m[k]
                    mark(e)
                    if (
                        "toolCall" in m
                        and case.get("ignore_first")
                        and sum(1 for x in events if x[1] == "end") < 2
                    ):
                        continue  # The robot drops calls of a question that goes on.
                    if "toolCall" in m:
                        called[0] = True
                    if (
                        "toolCall" in m
                        and case.get("look")
                        and any(f["name"] == "look" for f in m["toolCall"]["functionCalls"])
                    ):
                        f = next(f for f in m["toolCall"]["functionCalls"] if f["name"] == "look")
                        how = case["look"]
                        reply = {
                            "id": f["id"],
                            "name": "look",
                            "response": {"result": "사진을 한 장 찍어 보냈음"},
                        }
                        if how == "video":
                            await ws.send(
                                json.dumps(
                                    {
                                        "realtimeInput": {
                                            "video": {
                                                "data": case["image"],
                                                "mimeType": "image/jpeg",
                                            }
                                        }
                                    }
                                )
                            )
                        if how == "parts":
                            reply["parts"] = [
                                {"inlineData": {"mimeType": "image/jpeg", "data": case["image"]}}
                            ]
                        if how == "content":
                            await ws.send(
                                json.dumps(
                                    {
                                        "clientContent": {
                                            "turns": [
                                                {
                                                    "role": "user",
                                                    "parts": [
                                                        {
                                                            "inlineData": {
                                                                "mimeType": "image/jpeg",
                                                                "data": case["image"],
                                                            }
                                                        }
                                                    ],
                                                }
                                            ],
                                            "turnComplete": False,
                                        }
                                    }
                                )
                            )
                        await ws.send(json.dumps({"toolResponse": {"functionResponses": [reply]}}))
                        mark("sent picture " + how)
                    if (
                        "toolCall" in m
                        and not case.get("ignore_tools")
                        and m["toolCall"]["functionCalls"][0]["name"] != "look"
                    ):
                        await ws.send(
                            json.dumps(
                                {
                                    "toolResponse": {
                                        "functionResponses": [
                                            {
                                                "id": f["id"],
                                                "name": f["name"],
                                                "response": {
                                                    "result": case.get("results", {}).get(
                                                        f["name"], "했음"
                                                    )
                                                },
                                            }
                                            for f in m["toolCall"]["functionCalls"]
                                        ]
                                    }
                                }
                            )
                        )
                        mark("answered call")
                    if c.get("turnComplete"):
                        if called[0]:
                            called[0] = False
                        else:
                            ended.set()

            task = asyncio.create_task(reader())
            for step in case["steps"]:
                events = []
                start[0] = time.monotonic()
                ended.clear()
                row["steps"].append({"do": step, "events": events})
                for act in step:
                    if "text" in act:
                        await ws.send(
                            json.dumps(
                                {
                                    "clientContent": {
                                        "turns": [
                                            {"role": "user", "parts": [{"text": act["text"]}]}
                                        ],
                                        "turnComplete": True,
                                    }
                                }
                            )
                        )
                    if "begin" in act:
                        await ws.send('{"realtimeInput":{"activityStart":{}}}')
                        mark("begin")
                    if "wav" in act:
                        data = pcm(act["wav"]) + bytes(int(act.get("silence", 0) * 32000))
                        rates = act.get("rates", [16000])
                        for k, i in enumerate(range(0, len(data), 3200)):
                            rate = rates[min(k, len(rates) - 1)]
                            block = data[i : i + 3200]
                            if rate == 8000:
                                a = array.array("h", block)
                                block = array.array(
                                    "h", [(a[j] + a[j + 1]) // 2 for j in range(0, len(a) - 1, 2)]
                                ).tobytes()
                            await ws.send(
                                json.dumps(
                                    {
                                        "realtimeInput": {
                                            "audio": {
                                                "data": base64.b64encode(block).decode(),
                                                "mimeType": "audio/pcm;rate=%d" % rate,
                                            }
                                        }
                                    }
                                )
                            )
                            await asyncio.sleep(0.1)
                    if "end" in act:
                        ended.clear()
                        await ws.send('{"realtimeInput":{"activityEnd":{}}}')
                        mark("end")
                    if "sleep" in act:
                        await asyncio.sleep(act["sleep"])
                    if "wait" in act:
                        try:
                            await asyncio.wait_for(ended.wait(), act["wait"])
                        except asyncio.TimeoutError:
                            mark("timeout")
                        await asyncio.sleep(act.get("more", 0.3))
                    if task.done():
                        task.result()
                        raise RuntimeError("closed")
                save()
            task.cancel()
    except Exception as e:
        row["error"] = f"{type(e).__name__}: {str(e)[:300]}".replace(KEY, "***")
    save()


async def main():
    for case in plan:
        await session(case)
        await asyncio.sleep(1)
    log.append("done")
    save()
    print("끝났습니다. 창을 닫아도 됩니다.")


asyncio.run(main())
