// openhal.terminal.pty.session: one program on a terminal of its own -- what a system's binding gives
// (src/native/).
export module openhal.terminal.pty.session;

import std;
import openhal.terminal;

export namespace openhal::terminal::pty {

class Session {
public:
    // Ends the program if it runs and waits for it; `ended` has been told when this returns.
    virtual ~Session() = default;
    virtual bool resize(Size size) = 0;
    // What is typed. False when the program takes none: it does not read, or it has ended.
    virtual bool type(std::span<const std::byte> typed) = 0;
};

using Output = std::function<void(std::span<const std::byte>)>;
using Ended = std::function<void(Status)>;

// Starts `program` with the new terminal as its controlling terminal and its three streams. `output`
// and `ended` are called from a thread of the session's: `ended` once, after the last of the output.
std::expected<std::unique_ptr<Session>, std::string> run(const Program& program, Size size, Output output, Ended ended);

// Why no program can be put on a terminal here; empty when one can.
std::string unavailable();

// This program is no longer ended by what ends whoever started it -- a hang-up, a closing console, writing to
// who has gone: what is left and joined again outlives them. It says what it has to say on standard output.
void stand_apart();

// The words this program was started with, after its own name, as UTF-8.
std::vector<std::string> words_of(int argc, char** argv);

}  // namespace openhal::terminal::pty
