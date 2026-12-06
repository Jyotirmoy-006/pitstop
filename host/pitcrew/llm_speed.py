#!/usr/bin/env python3
"""Quick check: how fast does the local model answer a small C task? Usage: llm_speed.py [model]"""
import json
import sys
import time
import urllib.request

model = sys.argv[1] if len(sys.argv) > 1 else "qwen2.5-coder:7b"
body = {
    "model": model,
    "prompt": "Write a C function `float f(float x)` that returns x clamped to [-1, 1]. Only code.",
    "stream": False,
    "options": {"temperature": 0.2, "num_predict": 200},
}
t0 = time.time()
req = urllib.request.Request("http://127.0.0.1:11434/api/generate", data=json.dumps(body).encode(),
                             headers={"Content-Type": "application/json"})
r = json.loads(urllib.request.urlopen(req, timeout=600).read())
dt = time.time() - t0
tok = r.get("eval_count", 0)
print(f"{model}: {dt:.1f} s total, {tok} tokens, {tok / max(r.get('eval_duration', 1) / 1e9, 1e-9):.1f} tok/s")
print(r["response"][:400])
