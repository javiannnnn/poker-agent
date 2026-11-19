#!/usr/bin/env bash
# One-time dev environment setup inside WSL2 Ubuntu.
# Requires: g++ (C++20), python3-dev headers, uv. No sudo needed: cmake and
# ninja come from PyPI into the venv.
set -euo pipefail

VENV="${HOME}/.venvs/poker_agent"
REPO="$(cd "$(dirname "$0")/.." && pwd)"

command -v g++ >/dev/null || { echo "g++ missing: sudo apt-get install -y build-essential" >&2; exit 1; }
command -v uv >/dev/null || { echo "uv missing: curl -LsSf https://astral.sh/uv/install.sh | sh" >&2; exit 1; }

[ -d "$VENV" ] || uv venv --python python3 "$VENV"
VIRTUAL_ENV="$VENV" uv pip install --python "$VENV/bin/python" cmake ninja -e "${REPO}[dev]"

echo "Done. Activate with: source $VENV/bin/activate"
