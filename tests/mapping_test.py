#!/usr/bin/env python3
"""Fotograferar en virtuell utgång som är utspridd på en skärm, med det riktiga programmet.

  python tests/mapping_test.py "<WL Cue>" <tom mapp>

Bilden är röd till vänster och blå till höger. Halvorna läggs på skärmen med ett överlapp med mjuka kanter, den ena
vriden ett halvt varv, och en tredje del i ett hörn. Då syns det om delning, placering, vridning och kantblandning stämmer.
Skärmen har också en fördröjning, så att bilden som granskas har gått den vägen.
"""
import json, os, subprocess, sys

app, folder = sys.argv[1], sys.argv[2]
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")            # tyst, och på Mac utan att ta fokus från den som arbetar
os.environ.setdefault("SDL_MAC_BACKGROUND_APP", "1")
os.environ.setdefault("WLCUE_HIDDEN", "1")
os.makedirs(folder, exist_ok=True)
picture = os.path.abspath(os.path.join(folder, "picture.ppm"))
with open(picture, "wb") as f:
    row = b"\xff\x00\x00" * 200 + b"\x00\x00\xff" * 200
    f.write(b"P6\n400 100\n255\n" + row * 50 + bytes(b // 2 for b in row) * 50)      # nedre halvan är mörkare

rect = lambda x0, y0, x1, y1: [[x0, y0], [x1, y0], [x1, y1], [x0, y1]]
half_turn = lambda c: c[2:] + c[:2]
region = lambda r, c, **k: dict({"output": 0, "enabled": True, "rect": r, "corners": c, "blend": [0, 0, 0, 0], "gamma": 1.0, "brightness": 1}, **k)
outputs = [{"name": "Main", "display": 0, "width": 400, "height": 300, "fullscreen": False, "delay_ms": 200},
           {"name": "Wall", "stage": True, "width": 400, "height": 100, "transparent": True, "regions": [
               region([0, 0, 200, 100], rect(0, 0, .5, 1 / 3)),
               region([200, 0, 200, 100], half_turn(rect(.5, 0, 1, 1 / 3))),
               # Samma röda bit två gånger, med mjuka kanter som ligger på varandra: ljuset ska bli lika starkt i överlappet
               region([0, 0, 200, 50], rect(0, .5, .5, 2 / 3), blend=[0, 0, 100, 0]),
               region([0, 0, 200, 50], rect(.25, .5, .75, 2 / 3), blend=[100, 0, 0, 0])]}]
cues = [{"id": 1, "type": "image", "number": "1", "name": "p", "file": picture, "output": 1, "layer": 1, "opacity": 1, "fit": "fit", "armed": True}]
show = os.path.join(folder, "show.wlcue")
with open(show, "w") as f:
    json.dump({"format": "wlcue", "version": 1, "outputs": outputs, "settings": {"vsync": False}, "cues": cues}, f)
shot = os.path.join(folder, "shot.ppm")
subprocess.run([app, "--selftest", show, "--seconds", "3", "--shot", shot], check=True)
head = b"P6\n400 300\n255\n"
data = open(shot, "rb").read()
assert data.startswith(head), data[:20]
at = lambda x, y: tuple(data[len(head) + (y * 400 + x) * 3:][:3])


def check(what, x, y, want, slack=4):
    got = at(x, y)
    print(what, got)
    assert all(abs(a - b) <= slack for a, b in zip(got, want)), f"{what}: {got}, expected {want}"


check("left half, top", 100, 20, (255, 0, 0))
check("left half, bottom", 100, 80, (127, 0, 0))
check("right half, turned, top", 300, 20, (0, 0, 127))
check("right half, turned, bottom", 300, 80, (0, 0, 255))
check("sharp seam", 199, 20, (255, 0, 0))
check("sharp seam", 200, 20, (0, 0, 127))
check("nothing", 300, 280, (0, 0, 0))
check("before the overlap", 50, 175, (255, 0, 0))
check("after the overlap", 250, 175, (255, 0, 0))
# Två lager med alfa a och 1-a ovanpå varandra: a + (1-a)*(1-a), minst 3/4. På två projektorer läggs ljuset ihop och blir 1.
check("middle of the overlap", 150, 175, (191, 0, 0), 6)
print("mapping ok")
