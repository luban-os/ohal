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
if [ -n "$windows" ]; then
  driver=$(cygpath -w "$driver")
  # Vulkan's loader passes the variable over in a program with an administrator's rights, as a job here has: it reads this.
  powershell -NoProfile -Command "\$at = 'HKLM:\\SOFTWARE\\Khronos\\Vulkan\\Drivers'; New-Item -Force -Path \$at | Out-Null; New-ItemProperty -Force -Path \$at -Name '$driver' -PropertyType DWord -Value 0 | Out-Null"
fi
echo "VK_DRIVER_FILES=$driver" | tee -a "$GITHUB_ENV"
