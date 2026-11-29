#!/usr/bin/env python3
"""Build the SDK extras (SDL3, SDL3_mixer) from upstream sources with this
toolchain and install them into $NGAGESDK/sdk/extras -- the same location and
CMake package names (SDL3::SDL3, SDL3_mixer::SDL3_mixer) as before.

    python3 tools/build_extras.py [--work DIR] [--sdl-rev REV] [--mixer-rev REV]

Requires git, cmake and ninja.
"""
import argparse
import os
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))

SDL_REPO = "https://github.com/libsdl-org/SDL.git"
SDL_REV = "3b9070fc1a47c4dffc0d60ebad7868e227510b1b"          # main, 2026-11 (SDL 3.5.0)
MIXER_REPO = "https://github.com/libsdl-org/SDL_mixer.git"
MIXER_REV = "521829cef0c3d4d22f998c4ef602030024c3826f"        # sdl2-api-on-sdl3 (SDL3_mixer 3.0.0, Mix_* API)

MIXER_OPTIONS = {
    "BUILD_SHARED_LIBS": "OFF", "SDLMIXER_VENDORED": "OFF", "SDLMIXER_SAMPLES": "OFF", "SDLMIXER_TESTS": "OFF",
    "SDLMIXER_SNDFILE": "OFF", "SDLMIXER_FLAC": "OFF", "SDLMIXER_GME": "OFF", "SDLMIXER_MOD": "OFF",
    "SDLMIXER_MP3": "ON", "SDLMIXER_MP3_DRMP3": "ON", "SDLMIXER_MP3_MPG123": "OFF", "SDLMIXER_MIDI": "ON",
    "SDLMIXER_MIDI_FLUIDSYNTH": "OFF", "SDLMIXER_MIDI_NATIVE": "OFF", "SDLMIXER_MIDI_TIMIDITY": "ON",
    "SDLMIXER_OPUS": "OFF", "SDLMIXER_VORBIS": "STB", "SDLMIXER_WAVE": "ON", "SDLMIXER_WAVPACK": "OFF",
}


def sh(cmd, **kw):
    print("+", " ".join(cmd), flush=True)
    subprocess.check_call(cmd, **kw)


def fetch(repo, rev, dest):
    if not os.path.isdir(os.path.join(dest, ".git")):
        sh(["git", "init", "-q", dest])
        sh(["git", "-C", dest, "remote", "add", "origin", repo])
    sh(["git", "-C", dest, "fetch", "-q", "--depth", "1", "origin", rev])
    sh(["git", "-C", dest, "checkout", "-q", "FETCH_HEAD"])
    sh(["git", "-C", dest, "submodule", "update", "-q", "--init", "--depth", "1", "--recursive"])


def cmake_build(src, build, prefix, defs):
    toolchain = os.path.join(ROOT, "cmake", "ngage-toolchain.cmake")
    cmd = ["cmake", "-G", "Ninja", "-S", src, "-B", build, "-DCMAKE_TOOLCHAIN_FILE=" + toolchain,
           "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_INSTALL_PREFIX=" + prefix, "-DCMAKE_PREFIX_PATH=" + prefix]
    cmd += ["-D%s=%s" % kv for kv in defs.items()]
    sh(cmd)
    sh(["cmake", "--build", build])
    sh(["cmake", "--install", build])


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--work", default=os.path.join(ROOT, "build", "extras"))
    ap.add_argument("--prefix", default=os.path.join(ROOT, "sdk", "extras"))
    ap.add_argument("--sdl-rev", default=SDL_REV)
    ap.add_argument("--mixer-rev", default=MIXER_REV)
    ap.add_argument("--sdl-src", help="use an existing SDL checkout")
    ap.add_argument("--mixer-src", help="use an existing SDL_mixer checkout")
    a = ap.parse_args(argv)
    os.environ["NGAGESDK"] = ROOT
    os.makedirs(a.work, exist_ok=True)
    sdl = a.sdl_src or os.path.join(a.work, "SDL")
    mixer = a.mixer_src or os.path.join(a.work, "SDL_mixer")
    if not a.sdl_src:
        fetch(SDL_REPO, a.sdl_rev, sdl)
    if not a.mixer_src:
        fetch(MIXER_REPO, a.mixer_rev, mixer)
    if os.path.isdir(a.prefix):
        shutil.rmtree(a.prefix)
    cmake_build(sdl, os.path.join(a.work, "build-sdl3"), a.prefix,
                {"SDL_SHARED": "OFF", "SDL_STATIC": "ON", "SDL_TESTS": "OFF", "SDL_EXAMPLES": "OFF"})
    cmake_build(mixer, os.path.join(a.work, "build-mixer"), a.prefix, MIXER_OPTIONS)
    print("extras installed in", a.prefix)
    return 0


if __name__ == "__main__":
    sys.exit(main())
