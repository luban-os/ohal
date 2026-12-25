#!/usr/bin/env bash
# A graphics card for a machine without one, named to the steps after this by VK_DRIVER_FILES: Mesa's lavapipe from xlings, and
# on macOS MoltenVK, which draws with the machine's own card by Metal.
set -euo pipefail
windows=; home=$HOME; driver=mesa-lavapipe
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) windows=1; home=$(cygpath "$USERPROFILE") ;; Darwin) driver=moltenvk ;; esac
for attempt in 1 2 3 4 5; do
  if xlings install -y $driver; then break; fi
  [ "$attempt" != 5 ] || { echo "::error::$driver could not be installed"; exit 1; }
  sleep 30
done
manifest=$(find "$home/.xlings/data/xpkgs/xim-x-$driver" -name '*icd*.json' | sort | tail -1)
[ -n "$manifest" ] || { echo "::error::$driver has no manifest"; exit 1; }
if [ -n "$windows" ]; then
  manifest=$(cygpath -w "$manifest")
  # Vulkan's loader passes the variable over in a program with an administrator's rights, as a job here has: it reads this.
  powershell -NoProfile -Command "\$at = 'HKLM:\\SOFTWARE\\Khronos\\Vulkan\\Drivers'; New-Item -Force -Path \$at | Out-Null; New-ItemProperty -Force -Path \$at -Name '$manifest' -PropertyType DWord -Value 0 | Out-Null"
fi
echo "VK_DRIVER_FILES=$manifest" | tee -a "$GITHUB_ENV"
