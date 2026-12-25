// openhal-cpu: the processors' provider of this system, started by whoever runs a machine with one end of a message
// connection as its input.
import std;
import openhal.cpu.hypervisor;
import openhal.cpu.provider;

int main() { return openhal::cpu::provider::program("openhal-cpu", openhal::cpu::hypervisor::open); }
