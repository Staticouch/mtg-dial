# PlatformIO post-build script: bundles everything needed to flash a board into one zip
# (dist/mtg-dial-<board>-<version>.zip) that the MTG Dial Flasher can install.
#
# Version comes from the FW_VERSION environment variable (set by the GitHub release
# workflow from the tag) or from `custom_fw_version` in platformio.ini.
Import("env")  # noqa: F821  (provided by PlatformIO)

import hashlib
import json
import os
import zipfile

DEFAULT_PARTS = [  # ESP32-S3 Arduino layout, used only if the platform doesn't tell us
    ("0x0000", "$BUILD_DIR/bootloader.bin"),
    ("0x8000", "$BUILD_DIR/partitions.bin"),
    ("0xe000", "$PROJECT_PACKAGES_DIR/framework-arduinoespressif32/tools/partitions/boot_app0.bin"),
]


def _opt(name, default):
    try:
        return env.GetProjectOption(name, default)  # noqa: F821
    except Exception:
        return default


_done = []


def make_package(source, target, env):
    if _done:
        return
    _done.append(True)
    board = _opt("custom_board_id", env.subst("$PIOENV"))
    version = os.environ.get("FW_VERSION") or _opt("custom_fw_version", "dev")
    build_dir = env.subst("$BUILD_DIR")

    extra = env.get("FLASH_EXTRA_IMAGES") or DEFAULT_PARTS
    parts = [(env.subst(off), env.subst(path)) for off, path in extra]
    app_off = env.subst("$ESP32_APP_OFFSET") or "0x10000"
    parts.append((app_off, os.path.join(build_dir, env.subst("${PROGNAME}.bin"))))

    missing = [p for _, p in parts if not os.path.isfile(p)]
    if missing:
        print("package_firmware: missing files, package not built:", missing)
        return

    dist = os.path.join(env.subst("$PROJECT_DIR"), "dist")
    os.makedirs(dist, exist_ok=True)
    zpath = os.path.join(dist, "mtg-dial-%s-%s.zip" % (board, version))
    manifest = {
        "name": "MTG Dial",
        "board": board,
        "version": version,
        "chip": "esp32s3",
        "parts": [],
    }
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED) as z:
        for off, path in parts:
            name = os.path.basename(path)
            z.write(path, name)
            manifest["parts"].append({"offset": off, "file": name})
        z.writestr("manifest.json", json.dumps(manifest, indent=2))
    ota = os.path.join(dist, "mtg-dial-%s-%s-ota.bin" % (board, version))  # app only, for Wi-Fi updates
    with open(parts[-1][1], "rb") as src, open(ota, "wb") as dst:
        dst.write(src.read())
    with open(zpath, "rb") as f:
        digest = hashlib.sha256(f.read()).hexdigest()
    with open(zpath + ".sha256", "w") as f:
        f.write("%s  %s\n" % (digest, os.path.basename(zpath)))
    print("package_firmware: wrote", zpath)


# "buildprog" runs on every build, even when nothing needed recompiling.
env.AddPostAction("buildprog", make_package)  # noqa: F821
env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", make_package)  # noqa: F821
