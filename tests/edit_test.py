#!/usr/bin/env python3
"""En extra dator styr och ändrar visningen, och en annan förbereder nästa del utan att det syns.

  python tests/edit_test.py "<WL Cue>" <tom mapp> [ffmpeg]
"""
import json, os, shutil, subprocess, sys, time

app, folder = sys.argv[1], os.path.abspath(sys.argv[2])
ffmpeg = sys.argv[3] if len(sys.argv) > 3 else "ffmpeg"
os.environ.setdefault("SDL_MAC_BACKGROUND_APP", "1")
os.environ.setdefault("WLCUE_HIDDEN", "1")
os.makedirs(folder, exist_ok=True)
at = lambda *p: os.path.join(folder, *p)
for d in ("got", "own"):
    shutil.rmtree(at(d), ignore_errors=True)
os.makedirs(at("own"))


def film(path, seconds, source):
    if not os.path.exists(path):
        subprocess.run([ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i", "%s=size=640x360:rate=50:duration=%d" % (source, seconds), "-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo:d=%d" % seconds,
                        "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", "-c:a", "aac", "-shortest", path], check=True)


film(at("main film.mp4"), 40, "testsrc2")
film(at("own", "main film.mp4"), 4, "smptehdbars")              # samma namn som huvuddatorns, men en annan film
film(at("own", "ny åäö.mp4"), 5, "testsrc")
cue = lambda n, **k: dict({"id": n, "number": str(n), "name": "c%d" % n, "armed": True, "layer": 1, "output": 0, "opacity": 1, "fit": "fit"}, **k)
cues = [cue(2, type="video", file=at("main film.mp4"))] + [cue(n, type="text", text="Text %d" % n) for n in (3, 4, 5, 6)]
outs = [{"name": "Main", "display": 0, "width": 320, "height": 180, "fullscreen": False}]
base = {"format": "wlcue", "version": 1, "outputs": outs, "settings": {"vsync": False}, "list": {"id": 1, "name": "Main list"}}
json.dump(dict(base, cues=cues), open(at("show.wlcue"), "w"))
json.dump(dict(base, cues=[]), open(at("empty.wlcue"), "w"))
PORT = 4889
ids = {n: {"id": "test-" + n, "name": n, "token": "secret-" + n} for n in ("main", "control", "prepare", "plain")}
json.dump(dict(ids["main"], role="main", port=PORT, folder=at("got", "main"), allowed=[dict(ids["control"], edit=True), dict(ids["prepare"], edit=True), ids["plain"]]), open(at("main.json"), "w"))
for n in ("control", "prepare", "plain"):
    json.dump(dict(ids[n], role="follower", port=PORT, host="127.0.0.1", folder=at("got", n)), open(at(n + ".json"), "w"))


def start(name, seconds):
    open(at(name + ".live"), "w").close()
    open(at(name + ".script"), "w").write("0 live 0\n0 listen %s\n" % at(name + ".live"))
    return subprocess.Popen([app, "--selftest", at("show.wlcue" if name == "main" else "empty.wlcue"), "--seconds", str(seconds), "--script", at(name + ".script"),
                             "--computers", at(name + ".json"), "--clock-log", at(name + ".log")], stdout=open(at(name + ".out"), "w"), stderr=subprocess.STDOUT)


def say(name, *lines):
    with open(at(name + ".live"), "a", encoding="utf-8") as f:
        f.write("".join(l + "\n" for l in lines))


def dump(name):
    path = at(name + ".dump")
    if os.path.exists(path):
        os.remove(path)
    say(name, "dump " + path)
    for _ in range(200):
        time.sleep(0.02)
        try:
            return json.load(open(path, encoding="utf-8"))
        except (OSError, ValueError):
            pass
    raise AssertionError(name + " does not answer")


def state(name):
    say(name, "status")
    time.sleep(0.15)
    return [l for l in open(at(name + ".out"), encoding="utf-8") if l.startswith("status")][-1].strip()


def until(what, fn, seconds=8):
    t = time.time()
    while time.time() - t < seconds:
        if fn():
            print("%-66s %.1f s" % (what, time.time() - t))
            return
        time.sleep(0.1)
    for n in ("main", "control", "prepare", "plain"):
        print(n, state(n), [(c["id"], c["name"]) for c in dump(n)["cues"]])
    raise AssertionError("never happened: " + what)


names = lambda n: [c["name"] for c in dump(n)["cues"]]
running = {n: start(n, 60) for n in ("main", "control", "prepare", "plain")}
try:
    until("everyone has the show", lambda: all(len(names(n)) == 5 for n in ("control", "prepare", "plain")))
    until("rights are known", lambda: "controls" in state("control") and "controls" in state("prepare"))
    assert "follows" in state("plain")
    # GO och en ändring från den extra datorn
    say("control", "select 3", "go")
    playing = lambda n: (["", ""] + open(at(n + ".log")).read().split("\n"))[-2].split()[2:]    # loggen kan vara tom i början
    until("GO on the extra computer starts the film on the main computer", lambda: any(x.startswith("2:") for x in playing("main")))
    say("plain", "go")                                          # får inte styra
    say("prepare", "prepare 1")
    until("the other one prepares", lambda: "prepares" in state("prepare"))
    say("control", "select 4", "name Changed here", "opacity 0.5")
    until("a change reaches the main computer", lambda: "Changed here" in names("main"))
    until("and the one that only follows", lambda: "Changed here" in names("plain"))
    assert "Changed here" not in names("prepare")
    # Samma cue ändras på två ställen, en ny film med ett upptaget namn, en borttagen cue
    say("prepare", "select 4", "opacity 0.25", "select 5", "name Prepared", "select 6", "delete", "file " + at("own", "main film.mp4"), "file " + at("own", "ny åäö.mp4"))
    until("the prepared copy is ready", lambda: "Prepared" in names("prepare") and len(names("prepare")) == 6)
    say("prepare", "go")
    time.sleep(1)
    assert "Prepared" not in names("main") and len(names("main")) == 5 and not any(x.startswith("1") for x in playing("main")), "what is prepared must not be seen"
    print("while preparing:", state("prepare"))
    running["prepare"].kill()                                   # det förberedda ska finnas kvar
    running["prepare"].wait()
    running["prepare"] = start("prepare", 30)
    until("the prepared work is there after a crash", lambda: "Prepared" in names("prepare") and len(names("prepare")) == 6)
    until("connected again", lambda: "prepares" in state("prepare") and os.path.getsize(at("prepare.log")) > 1000)
    time.sleep(1)
    say("prepare", "send")
    until("everything is on the main computer", lambda: "Prepared" in names("main"))
    time.sleep(1)
    m = dump("main")
    byid = {c["id"]: c for c in m["cues"]}
    assert byid[4]["name"] == "Changed here" and byid[4]["opacity"] == 0.25 and 6 not in byid and len(m["cues"]) == 6, m["cues"]
    new = [c for c in m["cues"] if c["id"] > 6]
    assert len(new) == 2 and all(os.path.exists(c["file"] if os.path.isabs(c["file"]) else at(c["file"])) for c in new), new
    sizes = sorted(os.path.getsize(c["file"] if os.path.isabs(c["file"]) else at(c["file"])) for c in new)
    assert sizes == sorted(os.path.getsize(at("own", f)) for f in ("main film.mp4", "ny åäö.mp4")), new
    assert any(x.startswith("2:") for x in playing("main")), "the film on the main computer was disturbed"
    until("nothing is left to send", lambda: state("prepare").startswith("status 0 unsent"))
    until("the follower got the new films", lambda: len([f for f in os.listdir(at("got", "plain")) if f.endswith(".mp4") and not f.startswith(".")]) == 3)
    for n in ("control", "prepare", "plain"):
        assert names(n) == names("main"), (n, names(n), names("main"))
    say("prepare", "prepare 0")
    until("back to running the show", lambda: "controls" in state("prepare"))
    # Ångra på huvuddatorn, och på den som ändrade
    say("main", "undo")
    until("undo on the main computer reaches everyone", lambda: all("Prepared" not in names(n) and len(names(n)) == 5 for n in running))
    say("control", "select 3", "name One", "undo")
    time.sleep(1.5)
    assert names("main")[1] == "c3" and names("control")[1] == "c3"
    # Två som ändrar hela tiden får till slut samma visning
    for k in range(12):
        say("control", "select 3", "name A%d" % k)
        say("prepare", "select 5", "name B%d" % k)
        say("main", "select 2", "name M%d" % k)
        time.sleep(0.13)
    until("three that change at once agree", lambda: all(names(n) == ["M11", "A11", "Changed here", "B11", "c6"] for n in running))
    # Den som styr sparar: det blir huvuddatorns egen fil. En dator som bara följer får inte.
    saved = lambda: [c["name"] for c in json.load(open(at("show.wlcue")))["cues"]]
    say("plain", "save")
    time.sleep(0.6)
    assert saved()[0] == "c2", saved()
    say("control", "save")
    until("the main computer saves its show", lambda: saved() == ["M11", "A11", "Changed here", "B11", "c6"])
finally:
    for p in running.values():
        p.terminate()
    for p in running.values():
        p.wait(20)
rows = [l.split() for l in open(at("main.log"))]
last = {}
worst = 0
for r in rows:
    for x in r[2:]:
        p = x.split(":")
        if len(p) > 2 and p[0] == "2":
            if "2" in last:
                worst = max(worst, abs((float(p[1]) - last["2"][1]) - (float(r[1]) - last["2"][0])))
            last["2"] = (float(r[1]), float(p[1]))
print("largest jump of the film on the main computer: %.1f ms" % (worst * 1000))
assert worst < 0.025
print("edit ok")
