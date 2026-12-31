#!/usr/bin/env python3
"""Fotograferar en övergång mitt i, med det riktiga programmet.

  python tests/crossfade_test.py "<WL Cue>" <tom mapp>

En röd bild ersätts av en blå. Rött och blått ska tillsammans ge full styrka hela vägen (ingen svacka mot svart),
och där bara den ena bilden finns ska den tona mot lagret under, inte försvinna med en kant.
"""
import json, os, subprocess, sys

app, folder = sys.argv[1], sys.argv[2]
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")            # tyst, och på Mac utan att ta fokus från den som arbetar
os.environ.setdefault("SDL_MAC_BACKGROUND_APP", "1")
os.environ.setdefault("WLCUE_HIDDEN", "1")
os.makedirs(folder, exist_ok=True)


def image(name, rgb):
    path = os.path.join(folder, name)
    with open(path, "wb") as f:
        f.write(b"P6\n160 90\n255\n" + bytes(rgb) * (160 * 90))
    return os.path.abspath(path)


base = {"type": "image", "armed": True, "layer": 1, "output": 0, "opacity": 1, "fit": "fit"}
cues = [dict(base, id=1, number="1", name="green", file=image("green.ppm", (0, 255, 0)), layer=0, **{"continue": "auto-continue"}),
        dict(base, id=2, number="2", name="red", file=image("red.ppm", (255, 0, 0))),
        dict(base, id=3, number="3", name="blue", file=image("blue.ppm", (0, 0, 255)), scale=0.5)]
show = os.path.join(folder, "show.wlcue")
with open(show, "w") as f:
    json.dump({"format": "wlcue", "version": 1, "outputs": [{"name": "Main", "display": 0, "width": 320, "height": 180, "fullscreen": False}],
               "settings": {"crossfade": True, "crossfade_time": 5, "vsync": False}, "cues": cues}, f)
shot = os.path.join(folder, "shot.ppm")
subprocess.run([app, "--selftest", show, "--seconds", "6", "--shot", shot], check=True)   # GO efter 0,5 och 3,5 s

data = open(shot, "rb").read()
assert data.startswith(b"P6\n320 180\n255\n"), data[:20]
px = data[len(b"P6\n320 180\n255\n"):]
at = lambda x, y: tuple(px[(y * 320 + x) * 3:(y * 320 + x) * 3 + 3])
middle, edge = at(160, 90), at(20, 90)
print("middle", middle, "edge", edge)
r, g, b = middle
assert 40 < r < 215 and g < 6 and abs(r + b - 255) < 6, "the crossfade dips or lets the layer below through"
r, g, b = edge
assert b < 6 and abs(r + g - 255) < 6 and abs(r - middle[0]) < 6, "outside the new picture the old one must fade to the layer below"
print("crossfade ok")
