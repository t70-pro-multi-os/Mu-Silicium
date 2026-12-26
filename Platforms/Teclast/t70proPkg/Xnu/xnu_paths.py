# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Keep XNU, test media and EFI outputs away from the installed firmware build."""
import os
from pathlib import Path

HOME = Path.home()
OUT = Path(os.environ.get("T70_BUILD_OUTPUT") or HOME / "out/t70pro-xnu").resolve()
if OUT.parent != (HOME / "out").resolve() or not OUT.name.startswith("t70pro-xnu"):
    raise SystemExit("Use a dedicated XNU directory under ~/out/t70pro-xnu*")
LOGS = HOME / "logs" / OUT.name
RELEASE = OUT / "RELEASE_CLANGPDB"
KERNEL = HOME / "src/xnu-mtk"
for directory in (OUT / "analysis", LOGS):
    directory.mkdir(parents=True, exist_ok=True)

if __name__ == "__main__":
    print(OUT)
