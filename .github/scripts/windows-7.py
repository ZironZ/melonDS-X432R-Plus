"""Prepare the pinned Qt 5 toolchain and package a portable Windows 7 SP1 build."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from urllib.parse import quote
import zipfile


ROOT = Path("build/win7-ci").resolve()
PREFIX = ROOT / "ucrt64"
BIN = PREFIX / "bin"
APP = ROOT / "app"
ARCHIVE = "libarchive-3.8.12.tar.xz"
ARCHIVE_SHA256 = "eee4c0cd98fd69ca77fa1d8aaca8fc5ecbb93551f3f577ab4fa81cee86faa950"


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def unpack(url, filename, digest, *members):
    path = ROOT / "downloads" / filename
    if not path.exists():
        subprocess.run(["curl.exe", "-fsSL", "--retry", "3", "-o", path, url], check=True)
    if sha256(path) != digest:
        raise ValueError(f"SHA-256 mismatch for {filename}")
    subprocess.run(["tar.exe", "-xf", path, "-C", ROOT, *members], check=True)


def prepare():
    (ROOT / "downloads").mkdir(parents=True, exist_ok=True)
    # Keep the compiler, import libraries and runtime DLLs from the same snapshot.
    for line in Path(__file__).with_suffix(".sha256").read_text().splitlines():
        digest, name = line.split()
        unpack("https://repo.msys2.org/mingw/ucrt64/" + quote(name), name, digest, "ucrt64")
    unpack("https://github.com/libarchive/libarchive/releases/download/v3.8.12/" + ARCHIVE,
           ARCHIVE, ARCHIVE_SHA256)


def dependencies(binary):
    table = subprocess.check_output([BIN / "objdump.exe", "-p", binary], text=True,
                                    errors="replace").split("The Export Tables")[0]
    if "pei-x86-64" not in table or "DLL Name:" not in table:
        raise ValueError(f"Expected x64 imports for {binary}")
    # Runtime lookup is fine. A direct import prevents startup on Windows 7.
    for name in ("CreateFile2", "VirtualAlloc2", "MapViewOfFile3", "UnmapViewOfFileEx",
                 "GetSystemTimePreciseAsFileTime", "WaitOnAddress", "SetThreadDescription"):
        if re.search(rf"\b{name}\b", table):
            raise ValueError(f"{binary.name} imports {name}")
    return re.findall(r"DLL Name:\s*(\S+)", table)


def stage(folder):
    plugins = PREFIX / "share/qt5/plugins"
    pending = [APP / "melonDS.exe", APP / "libshaderc_shared.dll",
               plugins / "platforms/qwindows.dll", plugins / "audio/qtaudio_windows.dll",
               plugins / "styles/qwindowsvistastyle.dll", *plugins.glob("imageformats/*.dll")]
    system = Path(os.environ["SystemRoot"]) / "System32"
    while pending:
        src = pending.pop()
        dst = folder / (src.relative_to(plugins) if src.is_relative_to(plugins) else src.name)
        if dst.exists():
            continue
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dst)
        for name in dependencies(dst):
            if name.lower() in ("vulkan-1.dll", "libshaderc_shared.dll"):
                raise ValueError(f"{src.name} requires {name} at startup")
            if (BIN / name).is_file():
                pending.append(BIN / name)
            elif not name.lower().startswith("api-ms-win-crt-") and not (system / name).exists():
                raise FileNotFoundError(f"Missing dependency of {src.name}: {name}")

    # Clean SP1 systems may have neither the UCRT update nor a Vulkan driver.
    sdk = Path(os.environ["ProgramFiles(x86)"]) / "Windows Kits/10/Redist"
    ucrt = sdk / "10.0.26100.0/ucrt/DLLs/x64"
    for dll in ucrt.glob("*.dll"):
        shutil.copyfile(dll, folder / dll.name)
    for required in ("ucrtbase.dll", "api-ms-win-crt-heap-l1-1-0.dll", "libarchive.dll"):
        if not (folder / required).is_file():
            raise FileNotFoundError(required)
    (folder / "qt.conf").write_text("[Paths]\nPrefix=.\nPlugins=.\n", encoding="ascii")
    for file in ("README.md", "LICENSE"):
        shutil.copyfile(file, folder / file)
    shutil.copytree(PREFIX / "share/licenses", folder / "licenses")
    shutil.copyfile(ROOT / "libarchive-3.8.12/COPYING", folder / "licenses/libarchive.txt")


def package():
    output = ROOT / "melonDS-windows-7-x86_64.zip"
    with tempfile.TemporaryDirectory(dir=ROOT) as temp:
        folder = Path(temp)
        stage(folder)
        with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED) as archive:
            for path in sorted(folder.rglob("*")):
                if path.is_file():
                    archive.write(path, path.relative_to(folder))

    # Exercise the actual ZIP without any compiler, Qt or MSYS2 paths.
    with tempfile.TemporaryDirectory(dir=ROOT) as temp:
        with zipfile.ZipFile(output) as archive:
            archive.extractall(temp)
        windows = Path(os.environ["SystemRoot"])
        env = {k: v for k, v in os.environ.items() if not k.startswith(("QT_", "VK_"))}
        env.update(PATH=f"{windows}/System32;{windows}", QT_QPA_PLATFORM="windows",
                   SDL_AUDIODRIVER="dummy", SDL_VIDEODRIVER="dummy", MELONDS_TEST_NO_VULKAN="1",
                   VK_DRIVER_FILES=str(Path(temp) / "missing-icd.json"))
        for flag in ("--test-video-settings", "--test-jit-regressions=instances"):
            subprocess.run([Path(temp) / "melonDS.exe", flag], cwd=temp, env=env,
                           check=True, timeout=120)
    (ROOT / "SHA256SUMS-windows-7-x86_64.txt").write_text(
        f"{sha256(output)}  {output.name}\n", encoding="ascii")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("step", choices=["prepare", "package"])
    if parser.parse_args().step == "prepare":
        prepare()
    else:
        package()
