#!/usr/bin/env python3
"""
Build the static project site (deployed on Vercel) from the repository:
  site/dashboard/index.html  = web/index.html (the real dashboard, unchanged) + the replay shim
  site/media/pitstop_demo.mp4 = the demo video, re-encoded for the web (if the render exists)
The telemetry itself (site/dashboard/replay.json) is recorded on QNX with
host/replay/record_telemetry.py.
    python site/build.py
SPDX-License-Identifier: MIT
"""
import os
import shutil
import subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

src = open(os.path.join(ROOT, "web", "index.html"), encoding="utf-8").read()
i = src.index("<script>")
out = (src[:i] + '<script src="replay.js"></script>\n' + src[i:]).replace(
    "<title>", "<title>Replay · ", 1)
open(os.path.join(HERE, "dashboard", "index.html"), "w", encoding="utf-8", newline="\n").write(out)
print("dashboard: web/index.html + replay shim")

video = os.path.join(ROOT, "video", "build", "pitstop_demo.mp4")
media = os.path.join(HERE, "media")
os.makedirs(media, exist_ok=True)
web = os.path.join(media, "pitstop_demo.mp4")
if os.path.exists(video) and os.path.exists(web) and os.path.getmtime(web) >= os.path.getmtime(video):
    print("media/pitstop_demo.mp4: up to date")
elif os.path.exists(video):
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-i", video, "-c:v", "libx264", "-preset", "slow",
                    "-crf", "27", "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "128k", "-movflags", "+faststart",
                    os.path.join(media, "pitstop_demo.mp4")], check=True)
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-ss", "177", "-i", video, "-frames:v", "1",
                    "-q:v", "3", os.path.join(media, "poster.jpg")], check=True)
    for f in ("pitstop_demo.mp4", "poster.jpg"):
        print("media/%s: %.1f MB" % (f, os.path.getsize(os.path.join(media, f)) / 1e6))
# the codelab, rendered from docs/CODELAB.md (repo links point to GitHub)
import re
import markdown  # pip install markdown
GH = "https://github.com/Jyotirmoy-006/pitstop/blob/main/"
md = open(os.path.join(ROOT, "docs", "CODELAB.md"), encoding="utf-8").read()
md = re.sub(r"\]\(\.\./([^)]+)\)", lambda m: "](" + GH + m.group(1) + ")", md)
md = re.sub(r"\]\(([A-Z]+\.md)\)", lambda m: "](" + GH + "docs/" + m.group(1) + ")", md)
body = markdown.markdown(md, extensions=["fenced_code", "tables", "sane_lists"])
page = open(os.path.join(HERE, "codelab", "template.html"), encoding="utf-8").read().replace("<!--BODY-->", body)
open(os.path.join(HERE, "codelab", "index.html"), "w", encoding="utf-8", newline="\n").write(page)
print("codelab: docs/CODELAB.md")

# captions for the video, from the narration timings of the edit (video/ is local, not in git)
plan = os.path.join(ROOT, "video", "build", "plan.json")
if os.path.exists(plan):
    import json
    def ts(t):
        return "%02d:%02d:%06.3f" % (t // 3600, t % 3600 // 60, t % 60)
    cues = ["WEBVTT", ""]
    for i, l in enumerate(json.load(open(plan))["lines"], 1):
        cues += [str(i), "%s --> %s" % (ts(l["start"]), ts(l["start"] + l["dur"])), l["text"], ""]
    open(os.path.join(media, "captions.vtt"), "w", encoding="utf-8", newline="\n").write("\n".join(cues))
    print("media/captions.vtt: %d cues" % (len(cues) // 4))

for img in ("dashboard_ai.png", "cell.png"):
    shutil.copy(os.path.join(ROOT, "docs", "img", img), os.path.join(media, img))
