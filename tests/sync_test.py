#!/usr/bin/env python3
"""Flera WL Cue på samma dator: en huvuddator, en följare från början, en som kommer in mitt i, och en som inte är godkänd.

  python tests/sync_test.py "<WL Cue>" <tom mapp> [ffmpeg]

Alla skriver datorns klocka, visningens klocka och bildnumret varje bildruta. Datorns klocka är gemensam här, så skillnaden går att räkna ut.
"""
import bisect, hashlib, json, os, socket, statistics, subprocess, sys, time

app, folder = sys.argv[1], os.path.abspath(sys.argv[2])
# Ljudkortets klocka ska vara den riktiga, så filmerna har ett tyst ljudspår i stället. På Mac tas inte fokus från den som arbetar.
os.environ.setdefault("SDL_MAC_BACKGROUND_APP", "1")
os.environ.setdefault("WLCUE_HIDDEN", "1")
ffmpeg = sys.argv[3] if len(sys.argv) > 3 else "ffmpeg"
PORT, CONTROL = 4899, 4898
os.makedirs(folder, exist_ok=True)
at = lambda *p: os.path.join(folder, *p)


def film(name, start, source):
    os.makedirs(os.path.dirname(at(name)), exist_ok=True)
    if not os.path.exists(at(name)):
        subprocess.run([ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i", source + "=size=1280x720:rate=50:duration=30", "-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo:d=30",
                        "-c:v", "libx264", "-preset", "veryfast", "-g", "25", "-pix_fmt", "yuv420p", "-c:a", "aac", "-shortest", at(name)], check=True)
    return at(name)


def picture(name, rgb):
    with open(at(name), "wb") as f:
        f.write(b"P6\n160 90\n255\n" + bytes(rgb) * (160 * 90))
    return at(name)


# Två filer i olika mappar heter lika, och ett namn har å, ä och ö.
a, b = film("ett/film.mp4", 0, "testsrc2"), film("två/film.mp4", 0, "smptehdbars")
photos = [picture("bild åäö %d.ppm" % k, (k * 60, 255 - k * 60, 128)) for k in range(4)]
cue = lambda n, **k: dict({"id": n, "number": str(n), "name": "c%d" % n, "armed": True, "layer": 1, "output": 0, "opacity": 1, "fit": "fit"}, **k)
cues = [cue(1, type="video", file=a), cue(2, type="video", file=b),
        cue(3, type="group", mode="slideshow", children=[cue(10 + k, type="image", file=p) for k, p in enumerate(photos)])]
outs = [{"name": "Main", "display": 0, "width": 320, "height": 180, "fullscreen": False}]
settings = {"crossfade": True, "crossfade_time": 0.5, "vsync": False}
json.dump({"format": "wlcue", "version": 1, "outputs": outs, "settings": settings, "cues": cues}, open(at("show.wlcue"), "w"))
json.dump({"format": "wlcue", "version": 1, "outputs": outs, "settings": settings, "cues": []}, open(at("empty.wlcue"), "w"))
open(at("off.script"), "w").write("0 live 0\n")
open(at("main.script"), "w").write("0 live 0\n13 seek 20\n")       # efter pausen

ids = {n: {"id": "test-" + n, "name": n, "token": "secret-" + n} for n in ("main", "early", "late", "stranger")}
json.dump(dict(ids["main"], role="main", port=PORT, allowed=[ids["early"], ids["late"]]), open(at("main.json"), "w"))
for n in ("early", "late", "stranger"):
    json.dump(dict(ids[n], role="follower", port=PORT, host="127.0.0.1", folder=at("got", n)), open(at(n + ".json"), "w"))


def start(name, show, seconds, *more):
    return subprocess.Popen([app, "--selftest", at(show), "--seconds", str(seconds), "--script", at("main.script" if name == "main" else "off.script"), "--computers", at(name + ".json"),
                             "--clock-log", at(name + ".log"), "--shot", at(name + ".ppm"), *more], stdout=open(at(name + ".out"), "w"), stderr=subprocess.STDOUT)


def do(cmd, **args):
    with socket.create_connection(("127.0.0.1", CONTROL), 3) as s:
        s.sendall((json.dumps({"id": 1, "cmd": cmd, "args": args}) + "\n").encode())
        text = b""
        while b'"reply"' not in text:
            text += s.recv(65536)
    line = [json.loads(l) for l in text.split(b"\n") if b'"reply"' in l][0]
    assert line["ok"], line


sha = lambda p: hashlib.sha256(open(p, "rb").read()).hexdigest()
got = lambda n: sorted(f for f in os.listdir(at("got", n)) if not f.startswith(".")) if os.path.isdir(at("got", n)) else []

running = [start("main", "show.wlcue", 27, "--control-port", str(CONTROL)), start("early", "empty.wlcue", 25), start("stranger", "empty.wlcue", 12)]
try:
    t0 = time.time()
    while len(got("early")) < 6 and time.time() - t0 < 12:
        time.sleep(0.1)
    print("files at the follower after %.1f s: %s" % (time.time() - t0, got("early")))
    time.sleep(1.5)
    do("go"); time.sleep(2.5)
    do("go"); time.sleep(1.5)
    running.append(start("late", "empty.wlcue", 14)); time.sleep(3)
    do("pauseAll", on=True); time.sleep(1)
    do("pauseAll", on=False); time.sleep(2.5)
    do("go"); time.sleep(2)
    do("stopAll")
finally:
    for p in running:
        p.wait(40)

want = sorted(sha(p) for p in [a, b] + photos)
for n in ("early", "late"):
    assert sorted(sha(at("got", n, f)) for f in got(n)) == want, (n, got(n))
assert not got("stranger"), "a computer that is not allowed got files"


def read(name):
    rows, shown = [], {}
    for line in open(at(name + ".log")):
        p = line.split()
        if len(p) < 2:
            continue
        now = {}
        for x in p[2:]:
            num, elapsed, pts, opacity = x.split(":")
            if float(pts) >= 0:
                shown[num] = float(pts)
            now[num] = (float(elapsed), shown.get(num), float(opacity))
        rows.append((float(p[0]), float(p[1]), now))
    return rows


main = read("main")
times = [r[0] for r in main]
for n in ("early", "late"):
    clock, frames, missing, wrong, first = [], [], 0, 0, None
    for t, shared, now in read(n):
        k = bisect.bisect(times, t)
        if k < 1 or k >= len(main) or t < times[0] + 1:
            continue
        m0, m1 = main[k - 1], main[k]
        if m1[0] - m0[0] > 0.1:
            continue
        x = (t - m0[0]) / (m1[0] - m0[0])
        error = shared - (m0[1] + (m1[1] - m0[1]) * x)
        if abs(error) > 5:
            continue                          # inte ansluten än
        clock.append(error * 1000)
        both = set(m0[2]) & set(m1[2])
        if first is None and now:
            first = t
        if first is None:
            continue
        missing += len(both - set(now)) > 0
        wrong += len(set(now) - set(m0[2]) - set(m1[2])) > 0
        for c in both & set(now):
            pts, a0, a1 = now[c][1], m0[2][c][1], m1[2][c][1]
            if c in ("1", "2") and None not in (pts, a0, a1):
                frames.append(0 if min(a0, a1) - 0.001 <= pts <= max(a0, a1) + 0.001 else round(min(abs(pts - a0), abs(pts - a1)) * 50))
    clock.sort()
    inside = lambda q: clock[int(q * (len(clock) - 1))]
    print("%-6s clock ms: median %.2f, 1%%..99%% %.2f..%.2f, worst %.2f..%.2f | film: same frame %.1f%%, one off %.1f%%, more %.1f%% (worst %d) of %d | cue lists differ in %d of %d frames"
          % (n, inside(.5), inside(.01), inside(.99), clock[0], clock[-1], 100 * frames.count(0) / len(frames), 100 * frames.count(1) / len(frames),
             100 * sum(f > 1 for f in frames) / len(frames), max(frames), len(frames), missing + wrong, len(clock)))
    assert abs(inside(.5)) < 2 and inside(.99) < 5 and inside(.01) > -5, "the clocks are too far apart"
    assert sum(f > 1 for f in frames) < len(frames) * 0.03, "the films are not in sync"
    assert missing + wrong < len(clock) * 0.03, "the computers play different cues"
print("sync ok")
