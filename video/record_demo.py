# Record the REAL dashboard (QNX target via http://localhost:8080) while a scripted demo runs.
# Frames come from the Chrome DevTools screencast (lossless-ish JPEG, real timestamps), the
# clicks are made on the real buttons, and every step is logged with its time and button box so
# the edit can show where the click happened. Nothing here is simulated.
#   python video/record_demo.py            -> video/build/rec/*.jpg, frames.json, marks.json
# SPDX-License-Identifier: MIT
import base64, json, os, sys, time, urllib.request
from playwright.sync_api import sync_playwright

URL = "http://localhost:8080/"
AI_ONLY = "--ai" in sys.argv
OUT = os.path.join(os.path.dirname(__file__), "build", "rec_ai" if AI_ONLY else "rec")
os.makedirs(OUT, exist_ok=True)
for f in os.listdir(OUT):
    os.remove(os.path.join(OUT, f))

frames, marks = [], []
t0 = None


def status():
    with urllib.request.urlopen(URL + "api/status", timeout=3) as r:
        return json.loads(r.read())


def main():
    global t0
    with sync_playwright() as p:
        b = p.chromium.launch(channel="msedge", headless=True, args=["--hide-scrollbars"])
        page = b.new_page(viewport={"width": 1920, "height": 1216}, device_scale_factor=1)
        page.goto(URL)
        page.wait_for_timeout(4000)
        cdp = page.context.new_cdp_session(page)

        def on_frame(ev):
            global t0
            ts = ev["metadata"]["timestamp"]
            if t0 is None:
                t0 = ts
            n = len(frames)
            with open(os.path.join(OUT, "f%06d.jpg" % n), "wb") as fh:
                fh.write(base64.b64decode(ev["data"]))
            frames.append(ts - t0)
            try:
                cdp.send("Page.screencastFrameAck", {"sessionId": ev["sessionId"]})
            except Exception:
                pass

        cdp.on("Page.screencastFrame", on_frame)
        cdp.send("Page.startScreencast", {"format": "jpeg", "quality": 90, "maxWidth": 1920,
                                          "maxHeight": 1216, "everyNthFrame": 1})
        wall0 = time.time()

        def now():
            return time.time() - wall0

        def mark(name, sel=None):
            box = None
            if sel:
                bb = page.locator(sel).first.bounding_box()
                box = [bb["x"], bb["y"], bb["width"], bb["height"]]
                page.locator(sel).first.click()
            marks.append({"name": name, "t": round(now(), 3), "box": box})
            print("%7.2f  %s" % (now(), name), flush=True)

        def wait(s):
            page.wait_for_timeout(int(s * 1000))

        btn = lambda c: 'button[data-cmd="%s"]' % c
        if AI_ONLY:
            # AI segment on its own: balance v1.0 in control (no integral, so "hold the centre" has
            # room to improve), then one preset goal; repeated until a run is promoted (max 3 runs)
            for run in range(3):
                mark("reset", btn("reset")); wait(4)
                mark("deploy_v1", btn("deploy balance_v1")); wait(17)
                mark("ai_goal", '.ai-preset[data-goal="preset:centre"]')
                t_ai = now(); st = ""
                while now() - t_ai < 300:
                    wait(2)
                    st = (page.text_content("#ai-chip-t") or "").lower()
                    if st in ("done", "failed") and now() - t_ai > 20:
                        break
                mark("ai_" + st); wait(8)
                if st == "done":
                    break
            cdp.send("Page.stopScreencast"); wait(1); b.close()
            json.dump(frames, open(os.path.join(OUT, "frames.json"), "w"))
            json.dump({"marks": marks, "frames": len(frames), "dur": frames[-1]}, open(os.path.join(OUT, "marks.json"), "w"), indent=1)
            print("frames:", len(frames)); return 0
        mark("reset", btn("reset")); wait(4)
        mark("deploy_v1", btn("deploy balance_v1")); wait(16)
        mark("deploy_v2", btn("deploy balance_v2")); wait(17)
        mark("v3_crash", btn("deploy v3_crash")); wait(12)
        mark("v3_drift", btn("deploy v3_drift")); wait(12)
        mark("v3_timebomb", btn("deploy v3_timebomb")); wait(16)
        mark("storm_on", "#btn-load"); wait(4)
        mark("kick_r", btn("kick 0.8")); wait(4)
        mark("kick_l", btn("kick -0.8")); wait(4)
        mark("storm_off", "#btn-load"); wait(3)
        mark("redeploy_v2", btn("deploy balance_v2")); wait(17)
        mark("kill_active", btn("kill active")); wait(6)
        mark("naive", btn("naive balance_v2")); wait(7)
        mark("reset2", btn("reset")); wait(4)
        mark("deploy_v2_ai", btn("deploy balance_v2")); wait(17)
        mark("ai_goal", '.ai-preset[data-goal="preset:centre"]')
        # wait for the pit crew to finish (it reports a result) or give up after 4 min
        t_ai = now()
        while now() - t_ai < 240:
            wait(2)
            st = (page.text_content("#ai-chip-t") or "").lower()
            if any(w in st for w in ("done", "failed", "gave up")) and now() - t_ai > 20:
                break
        mark("ai_done"); wait(8)
        cdp.send("Page.stopScreencast")
        wait(1)
        b.close()
    with open(os.path.join(OUT, "frames.json"), "w") as fh:
        json.dump(frames, fh)
    with open(os.path.join(OUT, "marks.json"), "w") as fh:
        json.dump({"marks": marks, "frames": len(frames), "dur": frames[-1] if frames else 0}, fh, indent=1)
    print("frames:", len(frames), "duration %.1f s" % (frames[-1] if frames else 0))


if __name__ == "__main__":
    sys.exit(main())
