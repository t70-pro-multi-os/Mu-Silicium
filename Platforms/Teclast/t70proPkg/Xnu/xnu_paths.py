# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Keep XNU, test media and EFI outputs away from the installed firmware build."""
import os
import sys
from pathlib import Path

MAC = sys.platform == "darwin"
HOME = Path.home() / "OrbStack/builder/home/builder" if MAC else Path.home()
if MAC:
    os.environ["T70_BUILD_LOCK"] = str(HOME / ".tmp/build.lock")
OUT = Path(os.environ.get("T70_BUILD_OUTPUT") or HOME / "out/t70pro-xnu").resolve()
if OUT.parent != (HOME / "out").resolve() or not OUT.name.startswith("t70pro-xnu"):
    raise SystemExit("Use a dedicated XNU directory under ~/out/t70pro-xnu*")
LOGS = HOME / "logs" / OUT.name
RELEASE = OUT / "RELEASE_CLANGPDB"
KERNEL = HOME / "src/xnu-mtk"
for directory in (OUT / "analysis", LOGS):
    directory.mkdir(parents=True, exist_ok=True)


def disk_tool(tool, *args):
    # Native Cocoa QEMU uses the very same ESP tools and GPT generator as the
    # builder. OrbStack shares /private/tmp, where the Mac keeps its QMP socket.
    if not MAC:
        return [tool, *args]
    def translate(value):
        if isinstance(value, Path) and value.is_relative_to(HOME):
            return Path("/home/builder") / value.relative_to(HOME)
        return value
    return ["orb", "-m", "builder", tool, *map(translate, args)]


if __name__ == "__main__":
    print(OUT)
