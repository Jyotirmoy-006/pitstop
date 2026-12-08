# Narration with Microsoft Edge neural TTS (free, needs internet): one MP3 per line + durations.
#   python video/voice.py  -> video/build/voice/<id>.mp3, video/build/voice/durations.json
# SPDX-License-Identifier: MIT
import asyncio, json, os, subprocess
import edge_tts

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "build", "voice")
os.makedirs(OUT, exist_ok=True)
cfg = json.load(open(os.path.join(HERE, "narration.json"), encoding="utf-8"))


def duration(path):
    r = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0", path],
                       capture_output=True, text=True)
    return float(r.stdout.strip())


async def main():
    durs = {}
    for ln in cfg["lines"]:
        path = os.path.join(OUT, ln["id"] + ".mp3")
        if not os.path.exists(path) or os.path.getsize(path) < 1000 or duration(path) < len(ln["text"].split()) / 5.0 or os.path.getmtime(path) < os.path.getmtime(os.path.join(HERE, "narration.json")):
            for attempt in range(6):
                try:
                    await edge_tts.Communicate(ln["text"], cfg["voice"], rate=cfg.get("rate", "+0%")).save(path)
                    # the service sometimes ends the stream early: expect at least ~5 words/s
                    if duration(path) < len(ln["text"].split()) / 5.0:
                        raise RuntimeError("truncated")
                    break
                except Exception as e:
                    print("  retry", ln["id"], type(e).__name__)
                    await asyncio.sleep(3 + 3 * attempt)
            else:
                raise SystemExit("TTS failed for " + ln["id"])
        durs[ln["id"]] = round(duration(path), 3)
        print("%-8s %5.2f s" % (ln["id"], durs[ln["id"]]))
    json.dump(durs, open(os.path.join(OUT, "durations.json"), "w"), indent=1)
    print("total speech %.1f s" % sum(durs.values()))


asyncio.run(main())
