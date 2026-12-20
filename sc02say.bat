@echo off
rem Say something with sc02py from this folder (after setup.bat):  sc02say "Hello there."   or   sc02say -o hello.wav "Hello there."
if not exist "%~dp0.venv\Scripts\sc02py.exe" (
    echo sc02say: not set up yet; run setup.bat first
    exit /b 1
)
"%~dp0.venv\Scripts\sc02py.exe" %*
