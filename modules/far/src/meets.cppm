// openhal.far.meets: the first word of a provider over a stream (openhal §3.6, §3.14).
export module openhal.far.meets;

import std;
import openhal.far.bell;
import openhal.link.talk;
export import openhal.far.line;
export import openhal.provider;

export namespace openhal::far {

// Why there is no such class of devices there, or what its provider has.
inline std::expected<provider::Hello, std::string> meet(Line& line, Bell& bell, std::string_view interface, std::chrono::nanoseconds most) {
    for (const auto until = link::now() + static_cast<std::uint64_t>(most.count()); link::now() < until;) {
        if (const auto first = line.next()) {
            auto message = wire::decode<provider::Common>(first->message);
            if (!message) return std::unexpected("the other computer does not say what it has");
            if (const auto* refused = std::get_if<provider::Refused>(&*message)) return std::unexpected(refused->reasons.empty() ? std::string{"the other computer refuses"} : refused->reasons.front());
            auto* const hello = std::get_if<provider::Hello>(&*message);
            if (!hello || hello->protocol != provider::kProtocol || !std::ranges::contains(hello->parts, provider::kFar)) return std::unexpected("the other computer does not say what it has");
            if (!std::ranges::contains(hello->interfaces, interface)) return std::unexpected(std::format("the other computer does not have {}", interface));
            return std::move(*hello);
        }
        if (line.over()) return std::unexpected(line.why().empty() ? "the other computer is gone" : line.why());
        bell.wait(until);
    }
    return std::unexpected("the other computer says nothing");
}

}  // namespace openhal::far
