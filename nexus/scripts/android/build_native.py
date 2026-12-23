#!/usr/bin/env python3
"""Configure and build libmain.so for arm64 (Into the Nexus). No device, no APK.

usage: python -I build_native.py [--state DIR] [--jobs N] [--clean-configure] [ninja targets / flags...]
Without targets: the runtime and SDL2, then everything.

Everything it makes goes into the state folder (default work/nexus), never into the tree.
Run it behind guard.py so it stops for games and measurements. The toolchains are shared and only read.
"""
import os
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")).replace("\\", "/")
TC = os.environ.get("NEXUS_TOOLCHAINS",
                    "toolchains")
HOST = os.environ.get("NEXUS_HOSTTOOLS", "toolchains/hosttools")
# The Python the build's generator scripts run with: 3.10 or newer.
PY = os.environ.get("NEXUS_PYTHON", os.path.dirname(ROOT) + "/rac-acit/tools/venv/Scripts/python.exe")


def configured_python(cache):
    """The Python the build folder was configured with, or None when it was not."""
    if not os.path.exists(cache):
        return None
    for line in open(cache, encoding="utf-8", errors="replace"):
        if line.startswith("Python3_EXECUTABLE:"):
            return line.split("=", 1)[1].strip()
    return ""


def opt(a, name, dflt):
    if name in a:
        i = a.index(name)
        v = a[i + 1]
        del a[i:i + 2]
        return v
    return dflt


def main():
    a = sys.argv[1:]
    state = opt(a, "--state", "work/nexus").replace("\\", "/")
    jobs = opt(a, "--jobs", "6")
    fresh = "--clean-configure" in a
    if fresh:
        a.remove("--clean-configure")
    b = state + "/native"
    os.makedirs(state + "/temp", exist_ok=True)
    env = dict(os.environ, TEMP=state + "/temp", TMP=state + "/temp")
    cmake, ninja = HOST + "/cmake/bin/cmake.exe", HOST + "/ninja.exe"
    if fresh or not os.path.exists(b + "/build.ninja") or configured_python(b + "/CMakeCache.txt") != PY:
        c = [cmake, "-S", ROOT + "/android/app/src/main/cpp", "-B", b, "-G", "Ninja", "-DCMAKE_MAKE_PROGRAM=" + ninja,
             "-DCMAKE_TOOLCHAIN_FILE=" + TC + "/android-ndk-r29/build/cmake/android.toolchain.cmake",
             "-DANDROID_ABI=arm64-v8a", "-DANDROID_PLATFORM=android-29", "-DANDROID_STL=c++_shared",
             "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_OBJECT_PATH_MAX=240",
             "-DPython3_EXECUTABLE=" + PY]
        if fresh:
            c.insert(1, "--fresh")
        r = subprocess.run(c, env=env).returncode
        if r:
            return r
    # The runtime first, all its errors at once: the lifted code (266 MB of source) only when that compiles.
    if not a:
        r = subprocess.run([ninja, "-C", b, "-j", jobs, "-k", "0", "ps3recomp_runtime", "SDL2"], env=env).returncode
        if r:
            return r
        a = ["-k", "0"]
    return subprocess.run([ninja, "-C", b, "-j", jobs] + a, env=env).returncode


if __name__ == "__main__":
    sys.exit(main())
