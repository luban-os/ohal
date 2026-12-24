// openhal-cpu-hvf: the provider program, started by whoever runs a machine with one end of a message
// connection as its input.
import std;
import openhal.cpu.provider;
import openhal.cpu.hvf;

int main() { return openhal::cpu::provider::program("openhal-cpu-hvf", openhal::cpu::hvf::serve); }
