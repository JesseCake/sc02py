@echo off
rem One-time setup for running sc02py straight from this folder on Windows (needs Python 3.9+ and
rem Visual Studio Build Tools with "Desktop development with C++").  Everything goes into .venv\ here.
rem   setup.bat             with playback through sounddevice
rem   setup.bat --no-play   without it (you can still record WAV files with -o)
rem Then:  sc02say "Hello there."
setlocal
cd /d "%~dp0"

set EXTRA=[play]
if /i "%~1"=="--no-play" set EXTRA=

set PY=
where py >nul 2>nul && set PY=py -3
if not defined PY where python >nul 2>nul && set PY=python
if not defined PY (
    echo setup.bat: Python 3.9 or newer is needed: https://www.python.org/downloads/ ^(tick "Add python.exe to PATH"^)
    exit /b 1
)
%PY% -c "import sys; sys.exit(sys.version_info < (3, 9))" || (
    echo setup.bat: Python 3.9 or newer is needed; this one is older.
    exit /b 1
)

if not exist .venv\Scripts\python.exe (
    echo Making .venv ...
    %PY% -m venv .venv || exit /b 1
)
echo Installing ^(this compiles the C speech engine^) ...
.venv\Scripts\python -m pip install --quiet --upgrade pip
.venv\Scripts\python -m pip install --quiet ".%EXTRA%"
if errorlevel 1 (
    echo.
    echo setup.bat: the install failed. The usual cause is a missing C compiler: install Visual Studio Build Tools
    echo ^(https://visualstudio.microsoft.com/visual-cpp-build-tools/^) with "Desktop development with C++", then run this again.
    exit /b 1
)
if defined EXTRA .venv\Scripts\python -m pip install --quiet ".[play,midi]" 2>nul || echo (MIDI support could not be installed; everything else works.)
if exist build rmdir /s /q build

.venv\Scripts\sc02py --show "Hello." >nul || exit /b 1
echo.
echo Ready. From this folder:
echo   sc02say "Hello, this is a cloned Votrax."              say it
echo   sc02say -o hello.wav "Hello, this is a cloned Votrax."   record it to hello.wav
echo   sc02say --help                                         all the options
