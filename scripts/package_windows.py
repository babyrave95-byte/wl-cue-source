#!/usr/bin/env python3
"""Gör ett fristående WL Cue för Windows: kopierar in alla DLL-filer och packar allt i en zip.

Körs i MSYS2 (CLANG64) efter bygget, normalt av .github/workflows/windows.yml:
  python scripts/package_windows.py <byggmapp>
"""
import glob, json, os, re, shutil, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.abspath(sys.argv[1])
OUT = os.path.join(BUILD, "paket")
PREFIX = subprocess.run(["cygpath", "-m", os.environ["MINGW_PREFIX"]], check=True, stdout=subprocess.PIPE, text=True).stdout.strip()
APP = "WL Cue"
VERSION = re.search(r"project\(WLCue VERSION ([\d.]+)", open(os.path.join(ROOT, "CMakeLists.txt"), encoding="utf-8").read())[1]
SOURCE = f"https://github.com/babyrave95-byte/wl-cue-source/tree/v{VERSION}"
DYNAMIC = ["SDL3.dll"]  # sdl2-compat laddar SDL3 under körning
# MSYS2:s Mesa ritar på processorn. Programmet ska använda grafikkortets egen drivrutin, som följer med Windows.
NEVER = {"opengl32.dll", "libgallium_wgl.dll"}


def imports(path):
    text = subprocess.run(["objdump", "-p", path], check=True, stdout=subprocess.PIPE, text=True, errors="replace").stdout
    return re.findall(r"DLL Name: (\S+)", text)


def collect(start):
    available = {name.lower(): name for name in os.listdir(os.path.join(PREFIX, "bin")) if name.lower() not in NEVER}
    found, todo = {}, [start] + [os.path.join(PREFIX, "bin", name) for name in DYNAMIC if name.lower() in available]
    for path in todo[1:]:
        found[os.path.basename(path)] = path
    while todo:
        for name in imports(todo.pop()):
            real = available.get(name.lower())
            if real and real not in found:  # allt annat följer med Windows
                found[real] = os.path.join(PREFIX, "bin", real)
                todo.append(found[real])
    return found


def owners_of(libraries):
    unix = subprocess.run(["cygpath", "-u", *libraries], check=True, stdout=subprocess.PIPE, text=True).stdout.split("\n")
    return sorted(set(subprocess.run(["pacman", "-Qoq", *[p for p in unix if p]], check=True, stdout=subprocess.PIPE, text=True).stdout.split()))


def licenses(packages, folder):
    for package in packages:
        name = re.sub(r"^mingw-w64-clang-x86_64-", "", package)
        source = os.path.join(PREFIX, "share", "licenses", name)
        if os.path.isdir(source):
            shutil.copytree(source, os.path.join(folder, name), dirs_exist_ok=True)


def write(folder, name, text):
    with open(os.path.join(folder, name), "w", encoding="utf-8", newline="\r\n") as f:
        f.write(text)


def source_text(packages):
    """Var källkoden finns: programmets, och exakt de versioner av biblioteken som ligger i paketet."""
    database = subprocess.run(["cygpath", "-m", "/var/lib/pacman/local"], check=True, stdout=subprocess.PIPE, text=True).stdout.strip()
    links = set()
    for package in packages:
        version = subprocess.run(["pacman", "-Q", package], check=True, stdout=subprocess.PIPE, text=True).stdout.split()[1]
        text = open(os.path.join(database, f"{package}-{version}", "desc"), encoding="utf-8").read()
        base = re.search(r"%BASE%\n(.+)", text)[1]
        links.add(f"https://repo.msys2.org/mingw/sources/{base}-{version.replace(':', '~')}.src.tar.zst")
    return (f"{APP} {VERSION}\nCopyright (C) 2026 Widelane\n\n"
            "This program is free software under the GNU General Public License,\n"
            "version 3 or later. There is no warranty. See LICENSE.txt.\n\n"
            f"Source code for exactly this version, with build instructions:\n{SOURCE}\n\n"
            "The program includes FFmpeg, x264, x265 and other libraries. Their licences\n"
            "are in the Licenses folder and in THIRD-PARTY.txt.\n"
            "Source code for the exact library versions in this package:\n\n"
            + "\n".join(sorted(links))
            + "\n\nThe libraries were built by MSYS2. Build recipes: https://github.com/msys2/MINGW-packages\n")


def third_party_text():
    """Licenser för koden som är inbyggd i programmet."""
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
    for name, path in {"NDI SDK headers": "ndi/Processing.NDI.Lib.h", "Blackmagic DeckLink SDK": "decklink/win/DeckLinkAPI.h"}.items():
        text = open(os.path.join(ROOT, "third_party", path), encoding="utf-8", errors="replace").read()
        comments = [c for c in re.findall(r"/\*.*?\*/|(?:^//[^\n]*\n)+", text, re.S | re.M) if "Permission is hereby granted" in c]
        if not comments:
            sys.exit(f"Licensen för {name} saknas i {path}")
        parts.append(f"==================== {name} ====================\n{comments[0]}\n")
    return "\n".join(parts)


on_site = json.load(open(os.path.join(ROOT, "website", "info.json"), encoding="utf-8"))["versions"][0]["version"]
if on_site != VERSION:
    sys.exit(f"CMakeLists.txt har version {VERSION} men website/info.json har {on_site}. De måste vara lika.")

shutil.rmtree(OUT, ignore_errors=True)
folder = os.path.join(OUT, APP)
os.makedirs(folder)
exe = os.path.join(folder, APP + ".exe")
shutil.copy(os.path.join(BUILD, APP + ".exe"), exe)
shutil.copy(os.path.join(ROOT, "resources", "wlcue-logo.png"), os.path.join(folder, "wlcue-logo.png"))
shutil.copytree(os.path.join(ROOT, "examples"), os.path.join(folder, "Examples"), dirs_exist_ok=True)
libraries = collect(exe)
for name, path in libraries.items():
    shutil.copy(path, os.path.join(folder, name))
packages = owners_of(list(libraries.values()))
licenses(packages, os.path.join(folder, "Licenses"))
shutil.copy(os.path.join(ROOT, "LICENSE"), os.path.join(folder, "LICENSE.txt"))
write(folder, "SOURCE.txt", source_text(packages))
write(folder, "THIRD-PARTY.txt", third_party_text())
archive = shutil.make_archive(os.path.join(OUT, f"WL-Cue-{VERSION}-win-x64"), "zip", OUT, APP)
print(f"{os.path.basename(archive)}: {len(libraries)} DLL-filer, {os.path.getsize(archive) / 1e6:.0f} MB")
