# The processors' providers

A provider is a program a machine starts with one end of a connection as its input (openhal §9.9).
`openhal-cpu-whp` needs the Windows feature HypervisorPlatform (as an administrator:
`DISM /Online /Enable-Feature /FeatureName:HypervisorPlatform /All`, then restart); without it it says
`refused`. It can take from itself only what Windows lets a running program give up: it can still read
what its user can read and reach the network. It says in `hello` how often a second the guest's time
stamp counter counts, as the platform says it or, where it does not, as measured: a Linux that cannot
measure it here is told it on its command line.

`openhal-cpu-hvf` needs the entitlement `com.apple.security.hypervisor`: `tools/sign-macos.sh <program>`
signs it ad hoc; without it the provider says `refused`. A Mac that is itself a virtual machine gives no
virtual machine (GitHub's do not), so openhal's checks of it are run by a person: `tools/try-on-a-mac.sh`
builds, signs and runs them, and prints what passed.

The cases of `openhal-cpu-kvm` for arm64 run on an emulated arm64 machine with KVM:
`tools/ci/arm64-kvm.sh`, with `qemu-system-aarch64` (or `QEMU`), `cpio` and `curl`; it fetches Alpine's
kernel and root files, whose digests it holds.
