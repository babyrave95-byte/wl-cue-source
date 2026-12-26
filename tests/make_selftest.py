#!/usr/bin/env python3
"""Gör en arbetsfil för självtestet av WL Cue med en cue per testfil.

  python tests/make_selftest.py <mapp med testfiler> <ut.wlcue>

Varje videofil blir en video-cue, ljudfiler ljud-cuer och bilder bild-cuer. Sist kommer en grupp som spelar
allt bildmaterial samtidigt i lager (belastningstest), en textcue, en fade och en stopp-cue.
"""
import json, os, sys

folder, out = sys.argv[1], sys.argv[2]
VIDEO = {".mov", ".mp4", ".wlc", ".mkv", ".avi"}
AUDIO = {".wav", ".mp3", ".flac", ".aif", ".aiff", ".m4a"}
IMAGE = {".png", ".jpg", ".jpeg", ".tif", ".tiff", ".bmp"}

cues, next_id = [], [1]


def cue(kind, **kw):
    c = {"id": next_id[0], "type": kind, "number": str(next_id[0]), "name": kw.pop("name", kind), "armed": True,
         "pre_wait": 0, "post_wait": 0, "continue": "none"}
    next_id[0] += 1
    c.update(kw)
    return c


files = sorted(f for f in os.listdir(folder) if os.path.isfile(os.path.join(folder, f)))
visual = []
for f in files:
    ext = os.path.splitext(f)[1].lower()
    path = os.path.abspath(os.path.join(folder, f))
    if ext in VIDEO:
        c = cue("video", name=f, file=path, loops=1, output=0, layer=1, opacity=1, fit="fit", scale=1, pos=[0, 0])
        visual.append(c)
    elif ext in AUDIO:
        c = cue("audio", name=f, file=path, loops=1, level_db=-6)
    elif ext in IMAGE:
        c = cue("image", name=f, file=path, output=0, layer=2, opacity=1, fit="fit", scale=0.4, pos=[300, 200], duration=2.5)
    else:
        continue
    cues.append(c)

# Alla videor på en gång, i lager, med text överst och en fade som tonar ut.
group = cue("group", name="All video at once", children=[])
for i, v in enumerate(visual):
    child = dict(v, id=next_id[0], number="", name="layer " + v["name"], layer=10 + i, scale=0.5,
                 pos=[(i % 3 - 1) * 600, (i // 3 - 1) * 300], loops=0)
    next_id[0] += 1
    group["children"].append(child)
text = cue("text", name="Title", text="WL Cue självtest\nåäö ÅÄÖ", font_size=90, output=0, layer=50, opacity=1, fit="fit", scale=1, pos=[0, 0],
           text_color=[1, 1, 1, 1], text_background=[0, 0, 0, 0.5], duration=0)
group["children"].append(text)
group["continue"] = "auto-continue"
group["post_wait"] = 2.5
cues.append(group)
cues.append(cue("fade", name="Fade the group", target=group["id"], fade_time=1.0, curve="s-curve", fade_level=True, target_level_db=-60,
                fade_opacity=True, target_opacity=0, stop_when_done=True))

ws = {"format": "wlcue", "version": 1,
      "outputs": [{"name": "Main", "display": 0, "width": 1920, "height": 1080, "fullscreen": False, "enabled": True, "background": [0, 0, 0]}],
      "settings": {"audio_device": "", "master_db": 0, "panic_fade": 1, "vsync": False},
      "cues": cues}
with open(out, "w", encoding="utf-8") as fh:
    json.dump(ws, fh, indent=2, ensure_ascii=False)
print(f"{out}: {len(cues)} cues, {len(visual)} videos")
