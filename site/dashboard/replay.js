/*
 * Replay shim for the static site: the real PitStop dashboard (web/index.html, unchanged),
 * fed with telemetry frames recorded from telemd on the QNX target instead of a live stream.
 * Loaded before the dashboard's own script. Commands are disabled.
 * SPDX-License-Identifier: MIT
 */
(() => {
  const ready = fetch("replay.json").then((r) => r.json());
  let speed = 1, startWall = 0, startRec = 0, active = null;

  // ---- banner: what this is, where we are in the recording, speed
  const css = document.createElement("style");
  css.textContent = `
  #rp-bar { position: fixed; left: 50%; top: 10px; transform: translateX(-50%); z-index: 9999; display: flex; gap: 14px;
    align-items: center; padding: 8px 16px; border-radius: 999px; background: rgba(15,23,42,.92); color: #e2e8f0;
    font: 600 13px "Segoe UI", system-ui, sans-serif; flex-wrap: wrap; justify-content: center; max-width: calc(100vw - 20px); box-shadow: 0 8px 30px rgba(0,0,0,.45); border: 1px solid #334155; }
  #rp-bar b { color: #fbbf24; letter-spacing: 1px; }
  #rp-bar .now { color: #67e8f9; font-family: ui-monospace, Consolas, monospace; }
  #rp-bar button { all: unset; cursor: pointer; padding: 3px 10px; border-radius: 999px; border: 1px solid #475569; }
  #rp-bar button.on { background: #2563eb; border-color: #2563eb; color: #fff; }
  #rp-bar a { color: #93c5fd; }
  #rp-prog { position: fixed; left: 0; top: 0; height: 3px; background: linear-gradient(90deg,#2563eb,#14b8a6); z-index: 9999; }
  #rp-toast { position: fixed; left: 50%; top: 56px; transform: translateX(-50%); z-index: 9999; padding: 8px 14px;
    border-radius: 10px; background: #7c2d12; color: #fff; font: 600 13px "Segoe UI", system-ui; opacity: 0; transition: opacity .3s; }`;
  document.head.appendChild(css);
  const bar = document.createElement("div");
  bar.id = "rp-bar";
  bar.innerHTML = `<b>REPLAY</b><span id="rp-src">loading the recording…</span><span class="now" id="rp-now"></span>
    <button data-s="1" class="on">1×</button><button data-s="2">2×</button><button data-s="4">4×</button>
    <button id="rp-again">↺ restart</button><a href="../">← project page</a>`;
  const prog = document.createElement("div");
  prog.id = "rp-prog";
  const toast = document.createElement("div");
  toast.id = "rp-toast";
  toast.textContent = "This is a replay of a real QNX recording: the buttons don't control anything here.";
  addEventListener("DOMContentLoaded", () => document.body.append(bar, prog, toast));
  bar.addEventListener("click", (e) => {
    const s = e.target.dataset && e.target.dataset.s;
    if (s) {
      const now = recNow();
      speed = +s;
      startWall = performance.now(); startRec = now;
      bar.querySelectorAll("button[data-s]").forEach((b) => b.classList.toggle("on", b.dataset.s === s));
    }
    if (e.target.id === "rp-again") location.reload();
  });
  const recNow = () => startRec + (performance.now() - startWall) / 1000 * speed;

  // ---- the stream: same interface the dashboard uses (onmessage / onerror / close)
  class ReplayEventSource {
    constructor() {
      this.onmessage = null; this.onerror = null; this.closed = false;
      active = this;
      ready.then((d) => this.play(d));
    }
    play(d) {
      const fr = d.frames, base = fr[0][0];
      const marks = d.marks.map(([t, c]) => [t - base, c]);
      const span = fr[fr.length - 1][0] - base;
      document.getElementById("rp-src").textContent = "recorded on QNX 8.0 · " + (d.source.match(/\d{4}-\d\d-\d\d/) || [""])[0];
      let i = 0;
      startWall = performance.now(); startRec = 0;
      const step = () => {
        if (this.closed) return;
        const now = recNow();
        while (i < fr.length && fr[i][0] - base <= now) {
          if (this.onmessage) this.onmessage({ data: fr[i][1] });
          i++;
        }
        const last = marks.filter((m) => m[0] <= now).pop();
        document.getElementById("rp-now").textContent =
          `${Math.min(now, span).toFixed(0)} / ${span.toFixed(0)} s` + (last ? ` · ${last[1]}` : "");
        prog.style.width = (100 * Math.min(1, now / span)) + "%";
        if (i < fr.length) requestAnimationFrame(step);
        else document.getElementById("rp-now").textContent += " · end of recording";
      };
      step();
    }
    close() { this.closed = true; }
  }
  window.EventSource = ReplayEventSource;

  // ---- commands: refused, with a short explanation; read-only API calls get an empty answer
  const realFetch = window.fetch.bind(window);
  window.fetch = (url, opts) => {
    if (typeof url === "string" && url.startsWith("/api/")) {
      if (opts && opts.method === "POST") {
        toast.style.opacity = 1;
        clearTimeout(toast._t);
        toast._t = setTimeout(() => (toast.style.opacity = 0), 2600);
        return Promise.resolve(new Response("replay: commands are disabled", { status: 403 }));
      }
      return Promise.resolve(new Response("", { status: 200 }));
    }
    return realFetch(url, opts);
  };
})();
