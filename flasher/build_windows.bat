@echo off
rem Builds "MTG Dial Flasher.exe" with every firmware zip in .\firmware packed inside.
rem Needs Python 3.10+ from python.org (tick "Add python.exe to PATH" when installing).
cd /d "%~dp0"
py -m pip install --upgrade -r requirements.txt pyinstaller || goto :fail
py -m PyInstaller --noconfirm --onefile --windowed --name "MTG Dial Flasher" ^
  --collect-all esptool --add-data "firmware;firmware" mtg_flasher.py || goto :fail
echo.
echo Done: dist\MTG Dial Flasher.exe
pause
exit /b 0
:fail
echo.
echo Build failed - see the messages above.
pause
exit /b 1
