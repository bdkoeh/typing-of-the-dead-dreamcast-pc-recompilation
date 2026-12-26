@echo off
rem The Typing of the Dead - native Windows build (static recompilation of the Dreamcast disc).
rem Enter = start/confirm, type to shoot, F11 or Alt+Enter = fullscreen, Alt+F4 = quit.
rem F9 = pause, F10 = mute, Ctrl+Up/Down = volume, F12 = screenshot.
rem Saves go to save\memcard.bin, settings to save\settings.ini.
cd /d "%~dp0"
if not exist bin\totd.exe (
  echo bin\totd.exe is missing - run: python tools\setup.py ^<folder with your .gdi^>
  pause
  exit /b 1
)
if not exist build mkdir build
start "The Typing of the Dead (log)" /min cmd /c "bin\totd.exe disc > build\play.log 2>&1"
