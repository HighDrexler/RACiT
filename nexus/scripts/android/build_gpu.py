"""Build the custom graphics driver loader for the Into the Nexus test app: libracit_gpu.so and libadrenotools'
hook libraries (android/gpu, the same source as the other Android versions'). A few small files, one minute.

    python -I build_gpu.py [--state DIR]

Everything goes to <state>/gpu; build_app.py picks the three libraries up from there.
"""
import argparse, pathlib, subprocess, sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
TOOLS = pathlib.Path("toolchains")
HOST = pathlib.Path("toolchains/hosttools")

ap = argparse.ArgumentParser()
ap.add_argument("--state", default="work/nexus")
out = pathlib.Path(ap.parse_args().state) / "gpu"
low = subprocess.BELOW_NORMAL_PRIORITY_CLASS
cmake, ndk = str(HOST / "cmake/bin/cmake.exe"), TOOLS / "android-ndk-r29"
subprocess.check_call([cmake, "-G", "Ninja", "-S", str(ROOT / "android/gpu"), "-B", str(out),
                       "-DCMAKE_MAKE_PROGRAM=" + (HOST / "ninja.exe").as_posix(),
                       "-DCMAKE_TOOLCHAIN_FILE=" + (ndk / "build/cmake/android.toolchain.cmake").as_posix(),
                       "-DANDROID_ABI=arm64-v8a", "-DANDROID_PLATFORM=android-29",
                       # static: the hooks need nothing from the APK in their linker namespace
                       "-DANDROID_STL=c++_static", "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_SHARED_LIBS=OFF"], creationflags=low)
sys.exit(subprocess.call([cmake, "--build", str(out), "-j", "2"], creationflags=low))
