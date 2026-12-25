#!/usr/bin/env bash
# A graphics card for a machine without one: Mesa's lavapipe from xlings, named to the steps after this by VK_DRIVER_FILES.
set -euo pipefail
windows=; home=$HOME; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) windows=1; home=$(cygpath "$USERPROFILE") ;; esac
for attempt in 1 2 3 4 5; do
  if xlings install -y mesa-lavapipe; then break; fi
  [ "$attempt" != 5 ] || { echo "::error::lavapipe could not be installed"; exit 1; }
  sleep 30
done
driver=$(find "$home/.xlings/data/xpkgs/xim-x-mesa-lavapipe" -name 'lvp_icd*.json' | sort | tail -1)
[ -n "$driver" ] || { echo "::error::lavapipe has no manifest"; exit 1; }
[ -z "$windows" ] || driver=$(cygpath -w "$driver")
echo "VK_DRIVER_FILES=$driver" | tee -a "$GITHUB_ENV"
