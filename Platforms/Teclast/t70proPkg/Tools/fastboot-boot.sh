#!/usr/bin/env bash
# Unified T70 Pro RAM-only `fastboot boot` launcher (handles omitted stock fastboot boot).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TOOL="$HERE/fastboot-ram-boot.py"
# The builder keeps its Python environment next to the checkout: ~/teclast-t70pro/.venv
ROOT="$(cd "$HERE/../../../../.." && pwd)"

if [[ "$(uname -s)" == "Darwin" ]]; then
  PY="${T70_MAC_PYTHON:-/opt/homebrew/bin/python3}"
  if [[ ! -x "$PY" ]]; then
    PY="$(command -v python3)"
  fi
else
  PY="${PYTHON_COMMAND:-$ROOT/.venv/bin/python}"
  if [[ ! -x "$PY" ]]; then
    PY="$(command -v python3)"
  fi
fi

exec "$PY" -B "$TOOL" "$@"
