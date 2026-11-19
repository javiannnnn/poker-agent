# Sourced by the infra scripts: loads the config and defines helpers.
set -euo pipefail
INFRA_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CONFIG="${CONFIG:-$INFRA_DIR/config.env}"
[ -f "$CONFIG" ] || { echo "missing $CONFIG (copy infra/config.env.example)" >&2; exit 2; }
set -a
# shellcheck source=/dev/null
. "$CONFIG"
set +a
REGION="${ZONE%-*}"
ABS_DIR="${ABS_DIR:-$HOME/.cache/poker_agent/abstraction/$ABS}"
RESULTS_DIR="${RESULTS_DIR:-$HOME/.cache/poker_agent/blueprints/$RUN}"
RUN_PREFIX="gs://$BUCKET/runs/$RUN"
g() { gcloud "$@" --project="$PROJECT"; }
die() { echo "error: $*" >&2; exit 1; }
