#!/bin/sh
# One-time setup for running sc02py straight from this folder, without installing it anywhere else.
#
#   ./setup.sh             build it (sound goes through PulseAudio/PipeWire, or sounddevice where there is neither)
#   ./setup.sh --no-play   build it without sounddevice/numpy (without PulseAudio/PipeWire, playback then uses a player program)
#
# Everything goes into .venv/ inside this folder; delete that folder to undo.  Then:  ./sc02say "Hello there."
set -e
cd "$(dirname "$0")"

EXTRA="[play]"
for arg in "$@"; do
    case "$arg" in
        --no-play) EXTRA="" ;;
        -h|--help) sed -n '2,7p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "setup.sh: unknown option $arg (try --help)" >&2; exit 2 ;;
    esac
done

say() { printf '%s\n' "$*"; }
fail() { printf '\nsetup.sh: %s\n' "$*" >&2; exit 1; }

# ---- what the build needs: Python 3.9+, its headers, venv, and a C compiler
PY=""
for c in python3 python; do
    if command -v "$c" >/dev/null 2>&1 && "$c" -c 'import sys; sys.exit(sys.version_info < (3, 9))' 2>/dev/null; then PY="$c"; break; fi
done
[ -n "$PY" ] || fail "Python 3.9 or newer is needed and wasn't found.
  Debian/Ubuntu/Raspberry Pi OS: sudo apt install python3 python3-venv python3-dev
  Fedora: sudo dnf install python3 python3-devel     macOS: https://www.python.org/downloads/ or brew install python"
say "Python:   $("$PY" --version 2>&1) ($PY)"

if ! "$PY" -c 'import venv, ensurepip' 2>/dev/null; then
    fail "Python's venv module is missing.
  Debian/Ubuntu/Raspberry Pi OS: sudo apt install python3-venv"
fi

CC_FOUND=""
for c in "${CC:-}" cc gcc clang; do
    [ -n "$c" ] && command -v "$c" >/dev/null 2>&1 && { CC_FOUND="$c"; break; }
done
[ -n "$CC_FOUND" ] || fail "no C compiler found; sc02py compiles its speech engine once, here.
  Debian/Ubuntu/Raspberry Pi OS: sudo apt install build-essential python3-dev
  Fedora: sudo dnf install gcc python3-devel     Arch: sudo pacman -S base-devel     macOS: xcode-select --install"
say "Compiler: $CC_FOUND"

if ! "$PY" -c 'import sysconfig, os, sys; sys.exit(not os.path.exists(os.path.join(sysconfig.get_paths()["include"], "Python.h")))'; then
    fail "Python's development headers (Python.h) are missing.
  Debian/Ubuntu/Raspberry Pi OS: sudo apt install python3-dev     Fedora: sudo dnf install python3-devel"
fi

# ---- build into .venv
if [ ! -x .venv/bin/python ]; then
    say "Making .venv ..."
    "$PY" -m venv .venv || fail "could not make .venv (on Debian/Ubuntu: sudo apt install python3-venv)"
fi
say "Installing (this compiles the C speech engine; it takes a few seconds) ..."
.venv/bin/python -m pip install --quiet --upgrade pip
if ! .venv/bin/python -m pip install --quiet ".$EXTRA"; then
    if [ -n "$EXTRA" ]; then
        say "Installing with playback support failed; trying without it (playback will use PulseAudio/PipeWire, or aplay and the like) ..."
        .venv/bin/python -m pip install --quiet . || fail "the install failed: see the messages above"
    else
        fail "the install failed: see the messages above"
    fi
fi
if [ -n "$EXTRA" ] && ! .venv/bin/python -m pip install --quiet ".[play,midi]" 2>/dev/null; then
    say "(MIDI support could not be installed; everything else works.  It needs python-rtmidi: see the README.)"
fi
rm -rf build src/*.egg-info

# ---- check it
.venv/bin/sc02py --show "Hello." >/dev/null || fail "installed, but sc02py doesn't run: see the messages above"
say ""
say "Ready. From this folder:"
say "  ./sc02say \"Hello, this is a cloned Votrax.\"              say it"
say "  ./sc02say -o hello.wav \"Hello, this is a cloned Votrax.\"   record it to hello.wav"
say "  ./sc02say --pitch 80 --rate 8 \"Slower and lower.\"        change the voice"
say "  ./sc02say < story.txt                                    read a text file aloud"
say "  ./sc02say --help                                         all the options"
