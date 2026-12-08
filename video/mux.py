# Lay the narration onto the rendered video at the times in plan.json, add a soft
# synthesised pad under it (ducked while the voice speaks), normalise loudness.
#   python video/mux.py [--no-music]   -> video/build/pitstop_demo.mp4
# SPDX-License-Identifier: MIT
import json, os, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__))
B = os.path.join(HERE, "build")
plan = json.load(open(os.path.join(B, "plan.json")))
END = plan["end"]
def arg(name, default):
    return sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default
video = arg("--video", os.path.join(B, "video_noaudio.mp4"))
out = arg("--out", os.path.join(B, "pitstop_demo.mp4"))
music = "--no-music" not in sys.argv

inputs, parts = ["-i", video], []
for i, l in enumerate(plan["lines"]):
    inputs += ["-i", os.path.join(B, "voice", l["id"] + ".mp3")]
    ms = int(round(l["start"] * 1000))
    parts.append("[%d:a]aresample=48000,aformat=channel_layouts=stereo,adelay=%d|%d[v%d]" % (i + 1, ms, ms, i))
n = len(plan["lines"])
f = parts + ["%samix=inputs=%d:normalize=0:dropout_transition=0,apad,atrim=0:%.3f[voice]" % ("".join("[v%d]" % i for i in range(n)), n, END)]
if music:
    # Soft pad: a slow A-major-ish chord of sines with gentle tremolo, low-passed.
    tones = "+".join("%.3f*sin(2*PI*%.2f*t)*(0.75+0.25*sin(2*PI*%.3f*t))" % (a, hz, lfo)
                     for a, hz, lfo in [(0.30, 110.0, 0.07), (0.22, 164.81, 0.05), (0.18, 220.0, 0.09),
                                        (0.12, 277.18, 0.06), (0.10, 329.63, 0.04)])
    f += ["aevalsrc='%s':s=48000:d=%.3f,aformat=channel_layouts=stereo,lowpass=f=900,"
          "afade=t=in:d=3,afade=t=out:st=%.3f:d=4,volume=0.11[pad]" % (tones, END, END - 4),
          "[voice]asplit=2[vo][sc]",
          "[pad][sc]sidechaincompress=threshold=0.02:ratio=6:attack=40:release=600[duck]",
          "[vo][duck]amix=inputs=2:normalize=0,loudnorm=I=-16:TP=-1.5:LRA=11[a]"]
else:
    f += ["[voice]loudnorm=I=-16:TP=-1.5:LRA=11[a]"]
cmd = ["ffmpeg", "-y", "-loglevel", "error"] + inputs + ["-filter_complex", ";".join(f),
       "-map", "0:v", "-map", "[a]", "-c:v", "copy", "-c:a", "aac", "-b:a", "192k", "-ar", "48000",
       "-t", "%.3f" % END, "-movflags", "+faststart", out]
subprocess.run(cmd, check=True)
print("wrote", out)
