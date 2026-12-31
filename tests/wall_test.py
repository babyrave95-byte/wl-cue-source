#!/usr/bin/env python3
"""En stor bild delad på två datorer med överlapp. Ljuset från båda ska tillsammans bli hela bilden.

  python tests/wall_test.py "<WL Cue>" <tom mapp>
"""
import json, os, shutil, subprocess, sys

app, folder = sys.argv[1], os.path.abspath(sys.argv[2])
os.environ.setdefault("SDL_AUDIODRIVER", "dummy")
os.environ.setdefault("SDL_MAC_BACKGROUND_APP", "1")
os.environ.setdefault("WLCUE_HIDDEN", "1")
os.makedirs(folder, exist_ok=True)
at = lambda *p: os.path.join(folder, *p)
shutil.rmtree(at("got"), ignore_errors=True)
W, H, OVER = 700, 100, 100                          # två skärmar på 400, med 100 gemensamma
color = lambda x: (x * 255 // (W - 1), 255 - x * 255 // (W - 1), 200)
with open(at("picture.ppm"), "wb") as f:
    f.write(b"P6\n%d %d\n255\n" % (W, H) + b"".join(bytes(color(x)) for x in range(W)) * H)
full = [[0, 0], [1, 0], [1, 1], [0, 1]]
region = lambda o, x, blend: {"output": o, "enabled": True, "rect": [x, 0, 400, H], "corners": full, "blend": blend, "gamma": 1.0, "brightness": 1}
screen = lambda name, on: {"name": name, "display": 0, "width": 400, "height": H, "fullscreen": False, "enabled": on}
outputs = [screen("Left", True), screen("Right", False),
           {"name": "Wall", "stage": True, "width": W, "height": H, "regions": [region(0, 0, [0, 0, OVER, 0]), region(1, 300, [OVER, 0, 0, 0])]}]
cue = {"id": 1, "type": "image", "number": "1", "name": "p", "file": at("picture.ppm"), "output": 2, "layer": 1, "opacity": 1, "fit": "fit", "armed": True}
show = {"format": "wlcue", "version": 1, "outputs": outputs, "settings": {"vsync": False}}
json.dump(dict(show, cues=[cue]), open(at("show.wlcue"), "w"))
json.dump(dict(show, cues=[]), open(at("empty.wlcue"), "w"))
right = {"id": "r", "name": "right", "token": "secret"}
json.dump({"id": "l", "name": "left", "token": "t", "role": "main", "port": 4891, "allowed": [right]}, open(at("left.json"), "w"))
# Den högra datorn har valt sin egen skärm.
json.dump(dict(right, role="follower", port=4891, host="127.0.0.1", folder=at("got"), outputs={"Left": {"enabled": False}, "Right": {"enabled": True, "display": 0}}), open(at("right.json"), "w"))
open(at("left.script"), "w").write("0 live 0\n3 key Space\n")
open(at("right.script"), "w").write("0 live 0\n")
running = [subprocess.Popen([app, "--selftest", at(s), "--seconds", str(t), "--script", at(n + ".script"), "--computers", at(n + ".json"), "--shot", at(n + ".ppm")],
                            stdout=open(at(n + ".out"), "w"), stderr=subprocess.STDOUT) for n, s, t in (("left", "show.wlcue", 7), ("right", "empty.wlcue", 6))]
for p in running:
    p.wait(30)


def read(name):
    data, head = open(at(name), "rb").read(), b"P6\n400 %d\n255\n" % H
    assert data.startswith(head), data[:20]
    return lambda x: tuple(data[len(head) + (50 * 400 + x) * 3:][:3]) if 0 <= x < 400 else (0, 0, 0)


left, right = read("left.ppm"), read("right.ppm.1.ppm")
worst = max(max(abs(a + b - c) for a, b, c in zip(left(x), right(x - 300), color(x))) for x in range(3, W - 3))
print("middle of the overlap: left %s + right %s, the picture is %s" % (left(350), right(50), color(350)))
print("largest difference over the whole width: %d of 255" % worst)
assert worst <= 5, "the two halves do not add up to the picture"
assert all(20 < v < 235 for v in left(350)[:2] + right(50)[:2]), "there is no soft edge"
print("wall ok")
