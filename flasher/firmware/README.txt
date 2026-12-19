Put firmware packages (mtg-dial-<board>-<version>.zip) here.
PlatformIO creates them in the project's dist\ folder on every build.
Zips in this folder are packed into the .exe by build_windows.bat, and the
program also reads a "firmware" folder sitting next to the .exe.
