# MTG Dial Flasher

A small Windows program that installs MTG Dial firmware over USB: no VS Code, no PlatformIO.

## Using it

1. Plug the Dial in with a USB-C **data** cable.
2. Open **MTG Dial Flasher.exe**. Windows may say "Windows protected your PC" the first time
   (the program isn't code-signed). Click **More info → Run anyway**.
3. Pick the **Device**. The **USB port** is picked for you (it shows as "ESP32-S3 board").
4. Pick the **Firmware** and click **Flash**.
5. If it can't connect, it tells you how to put the device in download mode (M5 Dial: hold G0 on
   the Stamp while plugging in USB).

**Erase everything first** wipes settings, names and game history. Leave it off for normal updates.

## Firmware sources

The Firmware list shows every package the program can find, newest first:

- **built in**: packed into the .exe when it was built.
- **firmware folder**: any `mtg-dial-*.zip` in a `firmware` folder next to the .exe.
- **GitHub**: downloaded with **Check for updates → Download update**.
- **chosen file**: picked with **Choose file...**.

A firmware package is a zip holding the .bin files plus a `manifest.json`. PlatformIO builds one
automatically in the project's `dist\` folder every time you build (see `tools/package_firmware.py`).

## Updates from GitHub

In **Settings**, enter your repo as `owner/name` (it must be public). The program then checks the
latest release when it opens. A release needs an asset named `mtg-dial-<board>-<version>.zip`
(board is `m5dial` or `waveshare-knob`). An optional `<same name>.sha256` file is used to check
the download isn't corrupt.

The included GitHub workflow (`.github/workflows/release.yml`) does all of this for you: push a tag
like `v0.2.0` and it builds the firmware and the flasher .exe, then publishes a release with both.

## Building the .exe yourself

1. Install Python 3.10+ from python.org (tick **Add python.exe to PATH**).
2. Build the firmware once in PlatformIO, then copy `dist\mtg-dial-m5dial-*.zip` into
   `flasher\firmware\` (this gets packed inside the .exe).
3. Double-click **build_windows.bat**. The program appears in `flasher\dist\`.

To run it without building, double-click **run_from_source.bat**.
