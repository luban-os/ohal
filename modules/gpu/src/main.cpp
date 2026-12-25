// openhal-gpu: the system's graphics cards for one program, which starts it with one end of a message connection as its input.
import std;
import openhal.gpu.provider;

// Threads may still wait in the driver, and what the program had there goes with the process.
int main() { std::_Exit(openhal::gpu::provider::program()); }
