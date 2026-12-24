// openhal-cpu-whp: the provider program, started by whoever runs a machine with one end of a message
// connection as its input.
import std;
import openhal.cpu.provider;
import openhal.cpu.whp;

int main() { return openhal::cpu::provider::program("openhal-cpu-whp", openhal::cpu::whp::serve); }
