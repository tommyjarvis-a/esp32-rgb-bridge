# PlatformIO pre-build step: validate credentials and keep compressed web files in sync.
Import("env")
from pathlib import Path
import gzip
import os
import shutil
import subprocess
import sys

root = Path(env.subst("$PROJECT_DIR"))


def fail(message):
    sys.stderr.write("Error: " + message + "\n")
    env.Exit(1)
    raise SystemExit(1)


def check_secrets():
    includes = Path(env.subst("$PROJECT_INCLUDE_DIR"))
    if not (includes / "secrets.h").is_file():
        fail("Copy include/secrets.example.h to include/secrets.h and edit it before building")

    # Compile the same header the firmware uses, including for filesystem-only builds.
    platform = env.PioPlatform()
    mcu = env.BoardConfig().get("build.mcu", "esp32")
    if mcu in ("esp32c3", "esp32c5", "esp32c6", "esp32h2"):
        package = "toolchain-riscv32-esp"
        arch = "riscv32-esp"
    else:
        package = "toolchain-xtensa-esp-elf"
        arch = "xtensa-" + mcu
    directory = platform.get_package_dir(package)
    if not directory:
        platform.install_package(package)
        directory = platform.get_package_dir(package)
    compiler = None
    if directory:
        suffix = ".exe" if os.name == "nt" else ""
        for name in (arch + "-elf-g++", "xtensa-esp-elf-g++"):
            candidate = Path(directory) / "bin" / (name + suffix)
            if candidate.is_file():
                compiler = str(candidate)
                break
    if not compiler:
        compiler = shutil.which(arch + "-elf-g++")
    if not compiler:
        fail("Could not find the ESP32 compiler needed to check include/secrets.h")

    command = [compiler, "-std=gnu++2a", "-fsyntax-only", "-x", "c++", "-I", str(includes)]
    flags = env.GetProjectOption("build_flags", [])
    if isinstance(flags, str):
        flags = [flags]
    parsed = env.ParseFlags([env.subst(flag) for flag in flags])
    for define in parsed.get("CPPDEFINES", []):
        if isinstance(define, (tuple, list)):
            command.append("-D" + str(define[0]) + "=" + str(define[1]))
        else:
            command.append("-D" + str(define))
    for undef in parsed.get("CPPUNDEF", []):
        command.append("-U" + str(undef))
    command.append("-")
    result = subprocess.run(
        command,
        input='#include "build_secrets.h"\n',
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    if result.stdout:
        sys.stdout.write(result.stdout)
    if result.stderr:
        sys.stderr.write(result.stderr)
    if result.returncode:
        fail("Credential checks failed. Fix include/secrets.h before building")


targets = list(COMMAND_LINE_TARGETS)
cleaning = env.IsCleanTarget() or (bool(targets) and all(t in ("clean", "cleanall") for t in targets))
if not cleaning:
    check_secrets()

data = Path(env.subst("$PROJECT_DATA_DIR"))
if not data.is_absolute():
    data = root / data
for name in ("index.html", "app.js", "app.css", "phone.css"):
    src = data / "static" / name
    dst = src.with_name(src.name + ".gz")
    raw = src.read_bytes()
    if not dst.exists() or gzip.decompress(dst.read_bytes()) != raw:
        dst.write_bytes(gzip.compress(raw, compresslevel=9, mtime=0))
