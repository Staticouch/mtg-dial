# PlatformIO pre-build script: passes the firmware version and board id into the code
# as FW_VERSION / FW_BOARD. Version comes from the FW_VERSION environment variable
# (set by the GitHub release workflow from the tag) or from custom_fw_version.
Import("env")  # noqa: F821
import os


def _opt(name, default):
    try:
        return env.GetProjectOption(name, default)  # noqa: F821
    except Exception:
        return default


version = os.environ.get("FW_VERSION") or _opt("custom_fw_version", "dev")
board = _opt("custom_board_id", env.subst("$PIOENV"))  # noqa: F821
env.Append(CPPDEFINES=[  # noqa: F821
    ("FW_VERSION", env.StringifyMacro(version)),  # noqa: F821
    ("FW_BOARD", env.StringifyMacro(board)),  # noqa: F821
])
print("Firmware version:", version, "board:", board)
