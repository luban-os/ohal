#!/usr/bin/env bash
# The arm64 KVM provider's cases on an arm64 Linux that has KVM: an emulated arm64 machine (QEMU, with EL2
# and a GICv3) boots Alpine's virt kernel, whose KVM is built in, with an initramfs of Alpine's minirootfs and
# the static programs built here. Needs mcpp, qemu-system-aarch64 (or $QEMU), cpio and curl; in CI, the job
# `arm64-kvm`. What is downloaded is kept in $OHAL_ARM64_DOWNLOADS where that is set, and checked each time.
set -euo pipefail
cd "$(dirname "$0")/../.."
qemu=${QEMU:-qemu-system-aarch64}
mirror=https://dl-cdn.alpinelinux.org/alpine/v3.22/releases/aarch64
kernel=netboot-3.22.8/vmlinuz-virt
kernel_sha=ebf299aa6829b15166008db24b076ac0a8b3e778c72ed66be488742aaf05d741
rootfs=alpine-minirootfs-3.22.8-aarch64.tar.gz
rootfs_sha=36091efacd083c1cf5a8c837272530bff4fc72db1fbfdef559f52de0d890bca4

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
downloads=${OHAL_ARM64_DOWNLOADS:-$work/downloads}
mkdir -p "$downloads"

# $1 from the mirror into the downloads, with the digest $2.
fetch() {
  local file="$downloads/${1##*/}"
  [ -f "$file" ] || curl -fsSL --retry 5 -o "$file" "$mirror/$1"
  echo "$2  $file" | sha256sum -c --quiet - || { rm -f "$file"; echo "arm64-kvm: $1 is not the file expected" >&2; exit 1; }
}
fetch "$kernel" "$kernel_sha"
fetch "$rootfs" "$rootfs_sha"

mkdir "$work/root"
tar -xzf "$downloads/$rootfs" -C "$work/root"
mkdir "$work/root/ohal"

# The newest program of a name that was built, copied at once: a later build may replace the directory it is in.
take() {
  local built
  built=$(find target/aarch64-linux-musl -type f -name "$1" -path '*/bin/*' -printf '%T@ %p\n' | sort -nr | head -1 | cut -d' ' -f2-)
  cp "${built:?arm64-kvm: $1 was not built}" "$work/root/ohal/"
}
mcpp build -p cpu --target aarch64-linux-musl
take openhal-cpu
mcpp test --no-run -p cpu --target aarch64-linux-musl
take provider_test
take kvm_test
cat > "$work/root/init" <<'INIT'
#!/bin/sh
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev 2>/dev/null
mount -t tmpfs tmp /tmp
dmesg | grep -i 'kvm' | head -5
cd /tmp && export HOME=/tmp MCPP_BIN_OPENHAL_CPU=/ohal/openhal-cpu
for cases in provider_test kvm_test; do /ohal/$cases; echo "OHAL-ARM64-STATUS $cases $?"; done
poweroff -f
INIT
chmod +x "$work/root/init"
(cd "$work/root" && find . | cpio -o -H newc --quiet | gzip -1) > "$work/initramfs.gz"

timeout 900 "$qemu" -M virt,virtualization=on,gic-version=3 -cpu max,pauth-impdef=on -smp 2 -m 2G \
  -nographic -no-reboot -kernel "$downloads/${kernel##*/}" -initrd "$work/initramfs.gz" \
  -append "console=ttyAMA0 rdinit=/init panic=-1 quiet" < /dev/null | tee "$work/console"

for cases in provider_test kvm_test; do
  grep -q "^OHAL-ARM64-STATUS $cases 0" "$work/console" || { echo "arm64-kvm: the cases of $cases did not pass" >&2; exit 1; }
done
[ "$(grep -c '0 failed, 0 skipped' "$work/console")" = 2 ] || { echo "arm64-kvm: a case was skipped with KVM here" >&2; exit 1; }
echo "arm64-kvm: PASS"
