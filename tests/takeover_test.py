#!/usr/bin/env python3
"""Huvuddatorn försvinner mitt i en film, reservdatorn tar över och en tredje dator följer med.

  python tests/takeover_test.py "<WL Cue>" <tom mapp> [ffmpeg] [alive]

Med "alive" lever huvuddatorn och ska i stället börja följa den nya, utan att bilden bryts. Sist tar den tillbaka visningen.
Allt körs på samma dator. Filmen ska gå vidare utan hopp på båda de som är kvar, och GO ska fungera på den nya huvuddatorn.
"""
import json, os, subprocess, sys, time

app, folder = sys.argv[1], os.path.abspath(sys.argv[2])
os.environ.setdefault("SDL_MAC_BACKGROUND_APP", "1")
os.environ.setdefault("WLCUE_HIDDEN", "1")
alive = "alive" in sys.argv
PORT = 4893 if alive else 4894
ffmpeg = sys.argv[3] if len(sys.argv) > 3 else "ffmpeg"
os.makedirs(folder, exist_ok=True)
at = lambda *p: os.path.join(folder, *p)
for n, src in ((1, "testsrc2"), (2, "smptehdbars")):
    if not os.path.exists(at("film%d.mp4" % n)):
        subprocess.run([ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i", src + "=size=1280x720:rate=50:duration=30", "-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo:d=30",
                        "-c:v", "libx264", "-preset", "veryfast", "-g", "25", "-pix_fmt", "yuv420p", "-c:a", "aac", "-shortest", at("film%d.mp4" % n)], check=True)
cue = lambda n, **k: dict({"id": n, "number": str(n), "name": "c%d" % n, "armed": True, "layer": 1, "output": 0, "opacity": 1, "fit": "fit"}, **k)
# Cue 2 startas av sig själv efter 11 s: det ska reservdatorn sköta, fast huvuddatorn är borta.
cues = [cue(1, type="video", file=at("film1.mp4"), post_wait=11, **{"continue": "auto-continue"}), cue(2, type="video", file=at("film2.mp4")), cue(3, type="text", text="Hej")]
outs = [{"name": "Main", "display": 0, "width": 320, "height": 180, "fullscreen": False}]
show = {"format": "wlcue", "version": 1, "outputs": outs, "settings": {"crossfade": True, "crossfade_time": 0.5, "vsync": False}}
json.dump(dict(show, cues=cues), open(at("show.wlcue"), "w"))
json.dump(dict(show, cues=[]), open(at("empty.wlcue"), "w"))
if alive:
    cues.append(cue(4, type="video", file=at("film1.mp4")))
    json.dump(dict(show, cues=cues), open(at("show.wlcue"), "w"))
ids = {n: {"id": "test-" + n, "name": n, "token": "secret-" + n} for n in ("main", "backup", "other")}
json.dump(dict(ids["main"], role="main", port=PORT, folder=at("got", "main"), allowed=[dict(ids["backup"], backup=True), ids["other"]]), open(at("main.json"), "w"))
for n in ("backup", "other"):
    json.dump(dict(ids[n], role="follower", port=PORT, host="127.0.0.1", folder=at("got", n)), open(at(n + ".json"), "w"))
scripts = {"main": "0 live 0\n4 key Space\n" + ("20.5 takeover\n" if alive else ""), "backup": "0 live 0\n12 takeover\n17.5 key Space\n%s19 shot %s\n" % ("18.5 key Space\n" if alive else "", at("backup.ui.ppm")), "other": "0 live 0\n"}
running = {}
import shutil
shutil.rmtree(at("got"), ignore_errors=True)
for n in ("main", "backup", "other"):
    open(at(n + ".script"), "w").write(scripts[n])
    running[n] = subprocess.Popen([app, "--selftest", at("show.wlcue" if n == "main" else "empty.wlcue"), "--seconds", "26" if alive else "20", "--script", at(n + ".script"), "--computers", at(n + ".json"),
                                   "--clock-log", at(n + ".log")], stdout=open(at(n + ".out"), "w"), stderr=subprocess.STDOUT)
if not alive:
    time.sleep(10)
    running["main"].kill()                        # strömmen går
for p in running.values():
    p.wait(40)


def read(name):
    out = []
    for line in open(at(name + ".log")):
        p = line.split()
        if len(p) >= 2:
            out.append((float(p[0]), float(p[1]), {x.split(":")[0]: [float(v) for v in x.split(":")[1:]] for x in p[2:]}))
    return out


logs = {n: read(n) for n in (("main", "backup", "other") if alive else ("backup", "other"))}
for n, rows in logs.items():
    worst, before, holes, seen, last_pts, stale = 0, {}, 0, set(), None, 0
    playing = False
    for t, _, now in rows:
        for c, (elapsed, pts, opacity) in now.items():
            if c in before and t - before[c][0] < 0.1:
                worst = max(worst, abs((elapsed - before[c][1]) - (t - before[c][0])))
            before[c] = (t, elapsed)
            seen.add(c)
        if any(c in now for c in ("1", "2", "4")):
            playing = True
            fresh = any(now[c][1] >= 0 for c in ("1", "2", "4") if c in now)
            if fresh or last_pts is None:
                last_pts = t
            stale = max(stale, t - last_pts)
        elif playing and "3" not in now:
            holes += 1
    print("%-6s largest jump in a playing cue %.1f ms, longest wait for a new frame %.0f ms, frames with nothing playing %d, cues seen %s" % (n, worst * 1000, stale * 1000, holes, sorted(seen)))
    assert seen == ({"1", "2", "3", "4"} if alive else {"1", "2", "3"}), "a cue never started"
    assert worst < 0.025, "the film jumped"
    assert stale < 0.15, "the picture stood still"
    assert holes == 0, "nothing was playing for a while"
a = json.load(open(at("backup.json")))
assert a["role"] == ("follower" if alive else "main") and {k["name"] for k in a["allowed"]} == {"other", "main"}, a
if alive:
    m = json.load(open(at("main.json")))
    assert m["role"] == "main" and a["host"] == "127.0.0.1" and [k["name"] for k in m["allowed"] if k.get("backup")] == ["backup"], m
    assert not os.path.exists(at("got", "main", "film1.mp4")), "files that were already there were copied"
out = open(at("backup.out")).read()
assert [k["name"] for k in a["allowed"] if k.get("backup")] == ["main"], "the old main computer becomes the backup"
if alive:
    after = [int(l.split("voices=")[1].split()[0]) for l in open(at("main.out")) if "voices=" in l]
    print("voices on the main computer:             ", after)
    assert max(after[14:19]) == 0, "the old main computer still plays sound"
    assert min(after[22:24]) >= 1, "no sound after the show was taken back"
voices = [int(l.split("voices=")[1].split()[0]) for l in out.split("\n") if "voices=" in l]
print("voices on the backup, one per second:", voices)
assert max(voices[:9]) == 0 and max(voices[13:17]) >= 1, "the backup plays sound only after it has taken over"
if alive:
    assert max(voices[22:]) == 0, "the backup still plays sound after it has handed the show back"
print("takeover ok")
