// openhal-cpu-kvm: the provider program, started by whoever runs a machine with one end of a message
// connection as its input.
import std;
import openhal.cpu.kvm;
import openhal.cpu.provider;

int main() { return openhal::cpu::provider::program("openhal-cpu-kvm", openhal::cpu::kvm::serve); }
