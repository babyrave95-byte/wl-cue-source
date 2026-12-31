#!/usr/bin/env python3
"""Gör ett fristående WL Cue för macOS: bygger in alla bibliotek, signerar lokalt och packar appen i en dmg.

  python3 scripts/package_mac.py            # resultatet hamnar i build-release/paket

Uppgraderar ingenting i Homebrew. Länkarna till källkoden hämtas ur recepten för just de versioner som är installerade.
"""
import glob, json, os, re, shutil, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build-release")
OUT = os.path.join(BUILD, "paket")
APP = "WL Cue"
VERSION = re.search(r"project\(WLCue VERSION ([\d.]+)", open(os.path.join(ROOT, "CMakeLists.txt"), encoding="utf-8").read())[1]
SOURCE = f"https://github.com/babyrave95-byte/wl-cue-source/tree/v{VERSION}-mac"  # Mac-paketet har en egen tagg när det byggs efter Windows-paketet


def run(*args):
    return subprocess.run(args, check=True, stdout=subprocess.PIPE, text=True).stdout


def references(path):
    own = run("otool", "-D", path).splitlines()[1:]
    names = [line.split(" (")[0].strip() for line in run("otool", "-L", path).splitlines()[1:]]
    return [n for n in names if n not in own and not n.startswith(("/usr/lib/", "/System/"))]


def rpaths(path):
    return re.findall(r"cmd LC_RPATH.*?path (.*?) \(offset", run("otool", "-l", path), re.S)


def resolve(ref, origin):
    folder = os.path.dirname(origin)
    if ref.startswith("@rpath/"):
        places = [os.path.join(r.replace("@loader_path", folder), ref[7:]) for r in rpaths(origin)]
        places += [os.path.join(folder, ref[7:]), os.path.join("/opt/homebrew/lib", ref[7:])]
    else:
        places = [ref.replace("@loader_path", folder)]
    for place in places:
        if os.path.exists(place):
            return os.path.realpath(place)
    sys.exit(f"Hittar inte {ref}, som behövs av {origin}")


def keg(library):
    """/opt/homebrew/Cellar/<namn>/<version>/lib/... -> (namn, version, mapp)"""
    top, rest = library.split("/Cellar/")
    name, version = rest.split("/")[:2]
    return name, version, os.path.join(top, "Cellar", name, version)


def bundle_libraries(app):
    main = os.path.join(app, "Contents", "MacOS", APP)
    frameworks = os.path.join(app, "Contents", "Frameworks")
    os.makedirs(frameworks, exist_ok=True)
    copied = {}  # verklig fil -> namn i appen

    def add(source, name):
        if source not in copied:
            copied[source] = name
            target = os.path.join(frameworks, name)
            shutil.copy(source, target)
            os.chmod(target, 0o755)
            fix(target, source)
        return copied[source]

    def fix(target, origin):
        for ref in references(origin):
            name = add(resolve(ref, origin), os.path.basename(ref))
            run("install_name_tool", "-change", ref, "@executable_path/../Frameworks/" + name, target)
        for path in rpaths(target):
            run("install_name_tool", "-delete_rpath", path, target)
        if target != main:
            run("install_name_tool", "-id", "@executable_path/../Frameworks/" + os.path.basename(target), target)

    fix(main, main)
    # sdl2-compat laddar SDL3 under körning.
    add(os.path.realpath("/opt/homebrew/opt/sdl3/lib/libSDL3.dylib"), "libSDL3.dylib")
    for file in [main, *glob.glob(os.path.join(frameworks, "*"))]:
        left = [r for r in references(file) if not r.startswith("@executable_path/")]
        if left:
            sys.exit(f"{file} pekar fortfarande utanför appen: {left}")
    return copied


def licenses(kegs, folder):
    for name, _, top in kegs:
        for file in os.listdir(top):
            path = os.path.join(top, file)
            if re.match(r"(LICEN[SC]E|COPYING|NOTICE|COPYRIGHT)", file, re.I) and os.path.isfile(path):
                os.makedirs(os.path.join(folder, name), exist_ok=True)
                shutil.copy(path, os.path.join(folder, name, file))


def source_text(kegs):
    links = []
    for name, version, top in kegs:
        # Homebrew sparar receptet som biblioteket byggdes med. Den första url:en är källkoden.
        recipe = open(os.path.join(top, ".brew", name + ".rb"), encoding="utf-8").read()
        url = re.search(r'^\s*url\s+"([^"]+)"', recipe, re.M)
        if not url:
            sys.exit(f"Hittar ingen källkodslänk för {name}")
        revision = re.search(r'^\s+revision:\s+"([0-9a-f]{40})"', recipe, re.M)
        links.append(f"{name} {version}\n  {url[1]}" + (f" (commit {revision[1]})" if revision and url[1].endswith(".git") else ""))
    return (f"{APP} {VERSION} for macOS\nCopyright (C) 2026 Widelane\n\n"
            "This program is free software under the GNU General Public License,\n"
            "version 3 or later. There is no warranty. See LICENSE.txt.\n\n"
            f"Source code for exactly this version, with build instructions:\n{SOURCE}\n\n"
            "The program includes FFmpeg, x264, x265 and other libraries. Their licences\n"
            "are in the Licenses folder and in THIRD-PARTY.txt.\n"
            "Source code for the exact library versions in this package:\n\n"
            + "\n".join(links)
            + "\n\nThe libraries were built by Homebrew. Build recipes: https://github.com/Homebrew/homebrew-core\n")


def third_party_text():
    deps = os.path.join(BUILD, "_deps")
    files = {"Dear ImGui": f"{deps}/imgui-src/LICENSE*", "LZ4": f"{deps}/lz4-src/lib/LICENSE*", "bc7enc_rdo": f"{deps}/bc7enc-src/LICENSE*",
             "JSON for Modern C++": f"{deps}/json-src/LICENSE*"}
    parts = [f"{APP} uses this code, built into the program.\n"]
    for name, pattern in files.items():
        found = glob.glob(pattern)
        if not found:
            sys.exit(f"Licensen för {name} saknas: {pattern}")
        parts.append(f"==================== {name} ====================\n" + open(found[0], encoding="utf-8", errors="replace").read())
    # Gränssnitten till NDI och DeckLink har sin licens överst i varje fil.
    for name, path in {"NDI SDK headers": "ndi/Processing.NDI.Lib.h", "Blackmagic DeckLink SDK": "decklink/linux/DeckLinkAPI.h"}.items():
        text = open(os.path.join(ROOT, "third_party", path), encoding="utf-8", errors="replace").read()
        comments = [c for c in re.findall(r"/\*.*?\*/|(?:^//[^\n]*\n)+", text, re.S | re.M) if "Permission is hereby granted" in c]
        if not comments:
            sys.exit(f"Licensen för {name} saknas i {path}")
        parts.append(f"==================== {name} ====================\n{comments[0]}\n")
    return "\n".join(parts)


on_site = json.load(open(os.path.join(ROOT, "website", "info.json"), encoding="utf-8"))["versions"][0]["version"]
if on_site != VERSION:
    sys.exit(f"CMakeLists.txt har version {VERSION} men website/info.json har {on_site}. De måste vara lika.")

run("cmake", "-S", ROOT, "-B", BUILD, "-DCMAKE_BUILD_TYPE=Release")
run("cmake", "--build", BUILD, "-j", "8", "--target", "wlcue")
shutil.rmtree(OUT, ignore_errors=True)
disk = os.path.join(OUT, "disk")
os.makedirs(disk)
app = os.path.join(disk, APP + ".app")
shutil.copytree(os.path.join(BUILD, APP + ".app"), app, symlinks=True)
copied = bundle_libraries(app)
for file in glob.glob(os.path.join(app, "Contents", "Frameworks", "*")):
    run("codesign", "--force", "--sign", "-", file)
run("codesign", "--force", "--sign", "-", app)
run("codesign", "--verify", "--deep", "--strict", app)
# Bygget byter bara filer inuti programmet, så dess eget datum kan vara dagar gammalt. Dock och Finder ser då inte att ikonen är ny.
os.utime(app)

os.symlink("/Applications", os.path.join(disk, "Applications"))
shutil.copytree(os.path.join(ROOT, "examples"), os.path.join(disk, "Examples"))
legal = os.path.join(disk, "Licences and source")
kegs = sorted({keg(path) for path in copied})
licenses(kegs, os.path.join(legal, "Licenses"))
shutil.copy(os.path.join(ROOT, "LICENSE"), os.path.join(legal, "LICENSE.txt"))
for name, text in {"SOURCE.txt": source_text(kegs), "THIRD-PARTY.txt": third_party_text()}.items():
    with open(os.path.join(legal, name), "w", encoding="utf-8") as f:
        f.write(text)
archive = os.path.join(OUT, f"WL-Cue-{VERSION}-mac-arm64.dmg")
run("hdiutil", "create", "-quiet", "-volname", APP, "-srcfolder", disk, "-format", "ULMO", "-ov", archive)
print(f"{archive}: {len(copied)} bibliotek, {os.path.getsize(archive) / 1e6:.0f} MB")
