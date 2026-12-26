"""구글 Gemini 키를 이 노트북의 .env 파일에만 저장합니다. 화면, 로그, 채팅에는 키를 남기지 않습니다."""

import json
import re
import sys
import urllib.error
import urllib.request
from pathlib import Path

ENV = Path(__file__).resolve().parents[2] / ".env"
NAME = "GEMINI_API_KEY"
MODEL = "models/gemini-live-1"


def usable(key):
    return 20 <= len(key) <= 220 and all(0x21 <= ord(c) <= 0x7E and c not in "\"'#\\=" for c in key)


def check(key, opener=urllib.request.urlopen):
    """Ask Google only for the list of models. The key goes in a header, not in the address."""
    found, page = set(), ""
    try:
        for _ in range(10):
            url = "https://generativelanguage.googleapis.com/v1beta/models?pageSize=200" + page
            with opener(
                urllib.request.Request(url, headers={"x-goog-api-key": key}), timeout=20
            ) as reply:
                data = json.load(reply)
            found |= {m.get("name") for m in data.get("models", [])}
            token = data.get("nextPageToken")
            if not token:
                break
            page = "&pageToken=" + urllib.request.quote(token)
    except urllib.error.HTTPError as error:
        return "refused" if error.code in (400, 401, 403) else "unreachable", found
    except (OSError, ValueError):
        return "unreachable", found
    return "ok" if MODEL in found else "no_model", found


def save(key, path=ENV):
    raw = path.read_bytes() if path.exists() else b""
    text = raw.decode("utf-8-sig")
    end = "\r\n" if "\r\n" in text else "\n"
    line = f"{NAME}={key}"
    lines = [old for old in text.splitlines() if not re.match(rf"\s*(export\s+)?{NAME}\s*=", old)]
    path.write_bytes((end.join([*lines, line]) + end).encode("utf-8"))


def note(result, models=()):
    """The result only. Never the key."""
    live = sorted(m for m in models if m and "live" in m)
    Path(__file__).with_name("gemini-key.json").write_text(
        json.dumps({"result": result, "live": live}), "utf-8"
    )


def window():
    import tkinter as tk

    root = tk.Tk()
    root.title("StackChan - 구글 키 넣기")
    root.attributes("-topmost", True)
    say = tk.StringVar(
        value="구글 AI Studio에서 만든 키를 복사한 뒤 아래 단추를 누르세요.\n키는 이 노트북에만 저장되고 화면에 보이지 않습니다."
    )
    tk.Label(
        root, textvariable=say, font=("Malgun Gothic", 12), justify="left", padx=24, pady=18
    ).pack()

    def paste():
        try:
            key = root.clipboard_get().strip()
        except tk.TclError:
            key = ""
        if not usable(key):
            say.set("복사된 내용이 구글 키 모양이 아닙니다.\n키를 다시 복사한 뒤 눌러 주세요.")
            return
        say.set("구글에 키가 맞는지 확인하는 중입니다...")
        root.update()
        result, models = check(key)
        if result == "refused":
            say.set("구글이 이 키를 받아 주지 않았습니다.\n키를 다시 복사해서 눌러 주세요.")
            return
        save(key)
        note(result, models)
        root.clipboard_clear()
        button.pack_forget()
        say.set(
            {
                "ok": "저장했습니다. 실시간 음성 모델도 쓸 수 있습니다.\n이 창은 닫으셔도 됩니다.",
                "no_model": "저장했습니다. 다만 실시간 모델이 목록에 없어 제가 더 확인하겠습니다.\n이 창은 닫으셔도 됩니다.",
                "unreachable": "저장했습니다. 인터넷 문제로 확인은 못 했습니다.\n이 창은 닫으셔도 됩니다.",
            }[result]
        )

    button = tk.Button(
        root,
        text="복사한 키 붙여넣고 저장",
        font=("Malgun Gothic", 13, "bold"),
        command=paste,
        padx=16,
        pady=8,
    )
    button.pack(pady=(0, 20))
    root.mainloop()


if __name__ == "__main__":
    sys.exit(window())
