// openhal-cpu-kvm: the provider program, started by whoever runs a machine with one end of a message
// connection as its input.
import std;
import openhal.cpu.kvm;
import openkal.conn;
import openkal.stream;

int main() {
    kal_conn machine{};
    if (kal_conn_adopt(kal_stdin(), kal::conn::messages_with_handles.bits, &machine) != kal_ok) {
        std::println(std::cerr, "openhal-cpu-kvm: it is started by a machine, with the connection to it as its input (openhal §9.9)");
        return 2;
    }
    return openhal::cpu::kvm::serve(machine.h);
}
