"""Assemble a release kit: the Windows zip and the public source folder.

Usage: python tools/release/make_release.py --out <kit folder> [--data <game data folder>] [--no-build] [--docs-only]

--docs-only refreshes the source folder and the release notes and leaves the zip and the .apk as they are.
The Android app is built into the same kit folder by android/build_apk.py --release.

The zip holds the port's own program (heman-consolized.exe), SDL3.dll, a README and licences. It holds none of the
game's files: on first start the program copies them out of the player's own APK and OBB. The one piece of
the game's art in the zip is the program's icon, drawn at release time from the game data on this PC.

The source folder holds only the files named here, so nothing else in a working copy can get in.
Afterwards every file is scanned for the game's bytes and for private names, and any hit stops the
release. Private names come from this PC (Windows user, git identity, and optionally
private_names.txt beside CMakeLists.txt, one per line), so they never appear in this script.
"""
import argparse
import getpass
import glob
import hashlib
import os
import random
import re
import shutil
import subprocess
import sys
import zipfile

PORT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
EXT = os.path.join(PORT, "external")
DEFAULT_DATA = os.path.join(PORT, "..", "original", "gamedata")
GAME_LIB = os.path.join(PORT, "..", "original", "apk", "lib", "armeabi-v7a", "libnative-activity.so")

# The public source tree: every file is named or matched here.
SOURCE = [
    "CMakeLists.txt",
    "src/*.cpp", "src/*.h", "src/heman.rc", "src/heman.manifest", "src/version.h.in",
    "tools/build.sh", "tools/make_text_art.sh",
    "tools/release/make_release.py", "tools/release/make_icon.sh", "tools/release/README_PUBLIC.md",
    "tools/release/README.txt", "tools/release/CHANGELOG_*.md", "tools/release/licenses/*.txt",
    # not the pictures in android/res: they are drawn from the game's art
    "android/build_apk.py", "android/CMakeLists.txt", "android/AndroidManifest.xml",
    "android/java/com/orkosoftware/hemanconsolized/*.java", "android/res/*/*.xml",
    "ios/*.mm", "ios/*.txt", "ios/*.in", "ios/*.py", "ios/*.md", ".github/workflows/ios.yml", "tools/i686.cmake", "tools/test/*.cpp",
]
DISCORD = "https://discord.gg/2yk88JfcT9"  # goes in every README and changelog
GITIGNORE = "/external/\n/build*/\n/android/build-*/\n/android/out*/\n/android/local_paths.txt\n*.keystore\n/android/res/**/*.png\n/sdk/\n/gameroot/\n/game/\n/release/\n__pycache__/\n*.obb\n*.apk\n*.so\n"

LICENSES = [  # (file in the zip, source)
    ("SDL3.txt", os.path.join(EXT, "SDL", "LICENSE.txt")),
    ("zlib.txt", os.path.join(EXT, "zlib", "LICENSE")),
    ("dynarmic.txt", os.path.join(EXT, "dynarmic", "LICENSE.txt")),
    ("fmt.txt", os.path.join(EXT, "dynarmic", "externals", "fmt", "LICENSE")),
    ("mcl.txt", os.path.join(EXT, "dynarmic", "externals", "mcl", "LICENSE")),
    ("zydis.txt", os.path.join(EXT, "dynarmic", "externals", "zydis", "LICENSE")),
    ("zycore.txt", os.path.join(EXT, "dynarmic", "externals", "zycore", "LICENSE")),
    ("xbyak.txt", os.path.join(EXT, "dynarmic", "externals", "xbyak", "COPYRIGHT")),
    ("robin-map.txt", os.path.join(EXT, "dynarmic", "externals", "robin-map", "LICENSE")),
    ("boost.txt", os.path.join(PORT, "tools", "release", "licenses", "boost.txt")),
    ("dejavu-fonts.txt", os.path.join(PORT, "tools", "release", "licenses", "dejavu-fonts.txt")),
    ("llvm-mingw.txt", os.path.join(PORT, "tools", "release", "licenses", "llvm-mingw.txt")),
]
NOTICE = """heman-consolized.exe is built with LLVM-MinGW and includes its runtime libraries (llvm-mingw.txt).
It includes dynarmic (dynarmic.txt) with fmt, mcl, xbyak, Zydis, Zycore and robin-map, header parts of Boost
(boost.txt), zlib (zlib.txt) and stb_image / stb_image_write by Sean Barrett (public domain).
SDL3.dll is SDL 3 (SDL3.txt).
The words on Orko's sign are drawn with DejaVu Sans Condensed Bold (dejavu-fonts.txt).
"""


def version():
    text = open(os.path.join(PORT, "CMakeLists.txt"), encoding="utf-8").read()
    return re.search(r"project\(heman_port VERSION (\d+\.\d+\.\d+)", text).group(1)


def run(cmd, **kw):
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True, **kw)


def sh():
    for p in (r"C:\Program Files\Git\bin\sh.exe", r"C:\Program Files\Git\usr\bin\sh.exe"):
        if os.path.exists(p):
            return p
    return "sh"


def build(build_dir, icon):
    run(["cmake", "-S", PORT, "-B", build_dir, "-G", "Ninja", "-DCMAKE_C_COMPILER=clang",
         "-DCMAKE_CXX_COMPILER=clang++", "-DCMAKE_BUILD_TYPE=Release", "-DHEMAN_RELEASE=ON",
         "-DHEMAN_COPY_TO_GAMEROOT=OFF", "-DHEMAN_ICON=" + icon.replace("\\", "/")])
    run(["cmake", "--build", build_dir, "--clean-first"])


def source_files():
    out = []
    for pat in SOURCE:
        hits = sorted(glob.glob(os.path.join(PORT, pat)))
        if not hits:
            sys.exit(f"source file missing: {pat}")
        out += [os.path.relpath(h, PORT).replace("\\", "/") for h in hits]
    return out


def private_names():
    names = {getpass.getuser(), os.path.basename(os.path.expanduser("~"))}
    for key in ("user.name", "user.email"):
        r = subprocess.run(["git", "config", "--global", key], capture_output=True, text=True)
        if r.stdout.strip():
            names.add(r.stdout.strip())
            names.update(w for w in re.split(r"[\s@.]+", r.stdout.strip()) if len(w) >= 4)
    extra = os.path.join(PORT, "private_names.txt")
    if os.path.exists(extra):
        names.update(l.strip() for l in open(extra, encoding="utf-8") if l.strip())
    names.discard("")
    return sorted(n for n in names if len(n) >= 4)


def game_samples(data):
    """64-byte pieces of the game's program and some of its pictures and sounds."""
    rng = random.Random(1)
    pieces = []
    files = [GAME_LIB] if os.path.exists(GAME_LIB) else []
    for sub in ("screen-xlarge/textures/mu_menu", "screen-xlarge/textures/mu_orkominigame", "sounds"):
        files += sorted(glob.glob(os.path.join(data, sub, "*")))[:8]
    for f in files:
        if not os.path.isfile(f):
            continue
        b = open(f, "rb").read()
        if len(b) < 4096:
            continue
        for _ in range(24):
            o = rng.randrange(1024, len(b) - 64)
            piece = b[o:o + 64]
            if len(set(piece)) > 16:  # skip runs of padding that any file could hold
                pieces.append((os.path.basename(f), piece))
    return pieces


def scan(paths, names, pieces, allow_icon_in=None):
    bad = []
    pats = [(n, re.compile(re.escape(n).encode(), re.I)) for n in names]
    pats += [(n + " (UTF-16)", re.compile(re.escape(n.encode("utf-16-le")), re.I)) for n in names]
    for p in paths:
        b = open(p, "rb").read()
        for n, rx in pats:
            if rx.search(b):
                bad.append(f"{p}: private name {n!r}")
        for src, piece in pieces:
            if piece in b:
                bad.append(f"{p}: holds bytes of the game's {src}")
                break
        if os.path.basename(p) != os.path.basename(allow_icon_in or "") and re.search(rb"[A-Za-z]:[/\\](Users|DevTools|He-Man)", b):
            bad.append(f"{p}: holds a path from this PC")
    return bad


def sha256(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def windows_package(a, ver, out, pkg):
    build_dir = os.path.join(PORT, "build-release")

    icon = os.path.join(out, "heman.ico")
    run([sh(), os.path.join(PORT, "tools", "release", "make_icon.sh"), a.data, icon, os.path.join(out, "icon.png")])
    if not a.no_build:
        build(build_dir, icon)

    # ---- Windows package
    os.makedirs(os.path.join(pkg, "licenses"))
    shutil.copyfile(os.path.join(build_dir, "heman-consolized.exe"), os.path.join(pkg, "heman-consolized.exe"))
    shutil.copyfile(os.path.join(PORT, "sdk", "SDL3", "bin", "SDL3.dll"), os.path.join(pkg, "SDL3.dll"))
    readme = open(os.path.join(PORT, "tools", "release", "README.txt"), encoding="utf-8").read()
    with open(os.path.join(pkg, "README.txt"), "w", encoding="utf-8", newline="\r\n") as f:
        f.write(readme.replace("@VERSION@", ver))
    for name, src in LICENSES:
        shutil.copyfile(src, os.path.join(pkg, "licenses", name))
    with open(os.path.join(pkg, "licenses", "NOTICE.txt"), "w", encoding="utf-8", newline="\r\n") as f:
        f.write(NOTICE)


def check_docs(ver):
    """Every README and the changelog must exist for this version and carry the Discord invite."""
    for f in ("README.txt", "README_PUBLIC.md", f"CHANGELOG_{ver}.md"):
        p = os.path.join(PORT, "tools", "release", f)
        if not os.path.exists(p):
            sys.exit(f"release stopped: write tools/release/{f} first")
        if DISCORD not in open(p, encoding="utf-8").read():
            sys.exit(f"release stopped: tools/release/{f} lacks the Discord invite {DISCORD}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--data", default=DEFAULT_DATA, help="the game's data (for the icon and the scan)")
    ap.add_argument("--no-build", action="store_true", help="package the last release build again")
    ap.add_argument("--docs-only", action="store_true", help="refresh the source folder and release notes only")
    a = ap.parse_args()
    ver = version()
    check_docs(ver)
    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    for sub in ("repo",) if a.docs_only else ("package", "repo"):
        shutil.rmtree(os.path.join(out, sub), ignore_errors=True)
    pkg = os.path.join(out, "package")
    if not a.docs_only:
        windows_package(a, ver, out, pkg)
    shutil.copyfile(os.path.join(PORT, "tools", "release", f"CHANGELOG_{ver}.md"), os.path.join(out, f"RELEASE_NOTES_v{ver}.md"))

    # ---- public source tree
    repo = os.path.join(out, "repo")
    for rel in source_files():
        dst = os.path.join(repo, "README.md" if rel == "tools/release/README_PUBLIC.md" else rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(os.path.join(PORT, rel), dst)
    with open(os.path.join(repo, ".gitignore"), "w", encoding="utf-8", newline="\n") as f:
        f.write(GITIGNORE)

    # ---- checks
    names = private_names()
    pieces = game_samples(a.data)
    files = [os.path.join(d, f) for top in (pkg, repo) for d, _, fs in os.walk(top) for f in fs]
    problems = scan([f for f in files if os.path.basename(f) != "heman-consolized.exe"], names, pieces)
    # the program carries the icon (game art) by design; check it for everything else
    exe = os.path.join(pkg, "heman-consolized.exe")
    problems += [p for p in scan([exe], names, [x for x in pieces if x[0] != "HemanTop.png"]) if True]
    if problems:
        print("\n".join(problems))
        sys.exit("release stopped: fix the problems above")
    print(f"scanned {len(files)} files for {len(names)} private names and {len(pieces)} pieces of the game: clean")

    if a.docs_only:
        print("source folder and release notes refreshed; zip and .apk not touched")
        return
    zip_path = os.path.join(out, f"HeMan-Consolized-Windows-x64-v{ver}.zip")
    if os.path.exists(zip_path):
        os.remove(zip_path)
    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for d, _, fs in os.walk(pkg):
            for f in sorted(fs):
                p = os.path.join(d, f)
                z.write(p, os.path.join("HeMan-Consolized", os.path.relpath(p, pkg)))
    print(f"\n{zip_path}\n  {os.path.getsize(zip_path) / 1e6:.1f} MB  sha256 {sha256(zip_path)}")
    print(f"heman-consolized.exe sha256 {sha256(exe)}")


if __name__ == "__main__":
    main()
