// An ok image's system has no pseudo-terminal it can make: openhal-terminal makes them (openhal §10.7), and they are
// looked at over the openbus router whoever runs the image gives.
module openhal.terminal.pty.session;

import std;
import openhal.terminal;
import openhal.terminal.pty.bus;

namespace openhal::terminal::pty {

std::string unavailable() {
    return makers() ? "" : "an ok image makes no pseudo-terminal: openhal-terminal and an openbus router are to be given";
}

void stand_apart() {}

std::vector<std::string> words_of(int argc, char** argv) { return {argv + std::min(argc, 1), argv + argc}; }

std::expected<std::unique_ptr<Session>, std::string> run(const Program& program, Size size, Output output, Ended ended) {
    const auto made = makers();
    if (!made) return std::unexpected(unavailable());
    // A number no other on the router has (other programs may offer on it).
    static const std::uint32_t       first = std::random_device{}() >> 8;
    static std::atomic<std::uint32_t> next { 0 };
    const bus::At at{.router = made->router, .path = std::format("device/terminal/{}", first + next++)};
    auto started = bus::start(at, made->maker, program, size, std::move(output), std::move(ended), bus::Lifetime::bound);
    if (!started) return std::unexpected(started.error());
    return std::unique_ptr<Session>(std::move(*started));
}

}  // namespace openhal::terminal::pty
