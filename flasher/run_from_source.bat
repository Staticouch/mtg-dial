@echo off
rem Runs the flasher without building an .exe (needs Python 3.10+).
cd /d "%~dp0"
py -m pip install -q -r requirements.txt && py mtg_flasher.py
if errorlevel 1 pause
