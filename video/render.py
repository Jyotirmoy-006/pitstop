# Render scenes.html frame by frame (headless Edge) and encode with ffmpeg.
#   python video/render.py --stills 3 25 60      -> video/build/still_<t>.png (check single frames)
#   python video/render.py [--from 0 --to 30]    -> video/build/video_noaudio.mp4
# SPDX-License-Identifier: MIT
import json, os, subprocess, sys, time
from playwright.sync_api import sync_playwright

HERE = os.path.dirname(os.path.abspath(__file__))
B = os.path.join(HERE, "build")
URL = "file:///" + os.path.join(HERE, "scenes.html").replace("\\", "/")
plan = json.load(open(os.path.join(B, "plan.json")))
FPS = plan["fps"]


def arg(name, default):
    return float(sys.argv[sys.argv.index(name) + 1]) if name in sys.argv else default


def main():
    with sync_playwright() as p:
        b = p.chromium.launch(channel="msedge", headless=True, args=["--allow-file-access-from-files", "--hide-scrollbars"])
        page = b.new_page(viewport={"width": 1920, "height": 1080}, device_scale_factor=1)
        errs = []
        page.on("pageerror", lambda e: errs.append(str(e)))
        page.on("console", lambda m: errs.append(m.text) if m.type == "error" else None)
        page.goto(URL)
        page.evaluate("window.READY")
        if errs:
            print("page errors:", errs)
        if "--stills" in sys.argv:
            ts = [float(x) for x in sys.argv[sys.argv.index("--stills") + 1:]]
            for t in ts:
                # run the timeline up to t (some scenes keep small state, e.g. the chapter label)
                for tt in [max(0, t - 0.7 + i * 0.1) for i in range(8)]:
                    page.evaluate("t => window.seek(t)", tt)
                page.evaluate("t => window.seek(t)", t)
                out = os.path.join(B, "still_%s.png" % ("%.1f" % t).replace(".", "_"))
                page.screenshot(path=out)
                print(out)
            if errs:
                print("page errors:", errs[:5])
            b.close()
            return
        t0, t1 = arg("--from", 0.0), arg("--to", plan["end"])
        out = os.path.join(B, "video_noaudio.mp4" if (t0, t1) == (0.0, plan["end"]) else "part_%g_%g.mp4" % (t0, t1))
        ff = subprocess.Popen(["ffmpeg", "-y", "-loglevel", "error", "-f", "image2pipe", "-framerate", str(FPS), "-c:v", "mjpeg",
                               "-i", "-", "-c:v", "libx264", "-preset", "slow", "-crf", "15", "-pix_fmt", "yuv420p",
                               "-movflags", "+faststart", out], stdin=subprocess.PIPE)
        n0, n1 = int(round(t0 * FPS)), int(round(t1 * FPS))
        start = time.time()
        for n in range(n0, n1):
            page.evaluate("t => window.seek(t)", n / FPS)
            ff.stdin.write(page.screenshot(type="jpeg", quality=93))
            if n % 150 == 0:
                el = time.time() - start
                print("frame %d/%d  %.1f s  (%.0f ms/frame)" % (n, n1, n / FPS, 1000 * el / max(1, n - n0 + 1)), flush=True)
        ff.stdin.close(); ff.wait()
        b.close()
        print("wrote", out, "errors:", errs[:5])


if __name__ == "__main__":
    main()
