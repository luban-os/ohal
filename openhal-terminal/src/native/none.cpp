// Where there is no pseudo-terminal to use yet.
module openhal.terminal.pty.session;

import std;
import openhal.terminal;

namespace openhal::terminal::pty {

std::string_view unavailable() { return "no program can be put on a terminal on this system yet"; }

std::expected<std::unique_ptr<Session>, std::string> run(const Program&, Size, Output, Ended) {
    return std::unexpected(std::string(unavailable()));
}

}  // namespace openhal::terminal::pty
