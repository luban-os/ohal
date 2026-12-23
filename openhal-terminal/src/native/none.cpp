// Where there is no pseudo-terminal to use yet.
module openhal.terminal.pty.session;

import std;
import openhal.terminal;

namespace openhal::terminal::pty {

std::string unavailable() { return "no program can be put on a terminal on this system yet"; }

void stand_apart() {}

std::expected<std::unique_ptr<Session>, std::string> run(const Program&, Size, Output, Ended) {
    return std::unexpected(unavailable());
}

}  // namespace openhal::terminal::pty
