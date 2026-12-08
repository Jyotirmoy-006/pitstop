# Copy the recorded frame nearest to time t (s) to video/build/peek_<t>.jpg, for checking the edit.
#   python video/peek.py rec 43.5 [rec 50 ...]
import bisect, json, os, shutil, sys
HERE = os.path.dirname(os.path.abspath(__file__))
args = sys.argv[1:]
for i in range(0, len(args), 2):
    d, t = args[i], float(args[i + 1])
    fr = json.load(open(os.path.join(HERE, "build", d, "frames.json")))
    n = max(0, bisect.bisect_right(fr, t) - 1)
    dst = os.path.join(HERE, "build", "peek_%s_%s.jpg" % (d, ("%.1f" % t).replace(".", "_")))
    shutil.copy(os.path.join(HERE, "build", d, "f%06d.jpg" % n), dst)
    print(dst)
