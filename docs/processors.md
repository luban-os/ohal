# The processors' providers

A provider is a program a machine starts with one end of a connection as its input (openhal §9.9). It holds the
hypervisor, and gives up what else it can before the guest's first instruction. Where it can give no machine it says
`refused` and why.

Here it is one program, `openhal-cpu`, over the hypervisor of the system it was built for:

| Hypervisor | Needs | Gives up |
|---|---|---|
| `kvm` | a Linux on x86_64 or arm64, `/dev/kvm` | every file, program and system call that running the processors does not take |
| `whp`, the Windows Hypervisor Platform | Windows on x86_64 with the feature HypervisorPlatform | what Windows lets a running program drop: it starts no program and writes no file of its user's; it can still read what they can and reach the network |
| `hvf`, Hypervisor.framework | macOS 15 or later on Apple silicon, the entitlement `com.apple.security.hypervisor` | all that a sandbox can refuse |

**Another hypervisor** is a unit beneath `modules/cpu/src/native/` that answers `provider::Host`
(`openhal.cpu.provider`) and is named in `modules/cpu/mcpp.toml`. The conversation with the machine, the processors'
threads and what some hypervisors lack are there already, and `provider_test` holds it to openhal's checks.

**Windows.** An administrator switches the feature on, then restarts:
`DISM /Online /Enable-Feature /FeatureName:HypervisorPlatform /All`. The provider says in `hello` how often a second
the guest's time stamp counter counts, as the platform says it or, where it does not, as measured: a Linux that cannot
measure it there is told it on its command line.

**macOS.** `tools/sign-macos.sh <program>` signs it ad hoc. An idle processor looks again each millisecond, since the
framework's controller does not tell of an interrupt that waits. A Mac that is itself a virtual machine gives none
(GitHub's do not), so the provider has never started one there: `tools/try-on-a-mac.sh` builds, signs and runs openhal's
checks on a person's Mac, and prints what passed.

**arm64 on Linux.** The cases run on an emulated arm64 machine with KVM: `tools/ci/arm64-kvm.sh`, with
`qemu-system-aarch64` (or `QEMU`), `cpio` and `curl`; it fetches Alpine's kernel and root files, whose digests it holds.
