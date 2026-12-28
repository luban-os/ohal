// The program `openhal-display`, started as a program that wants a display starts it. No window is opened here.
import std;
import mcpplibs.mtest;
import openhal.client.displays;
import openhal.link;

using namespace mcpplibs::mtest;
using namespace openhal;

namespace {

// From this workspace's program, which is built without what its tests ask for besides.
std::expected<std::shared_ptr<client::Displays>, std::string> open(std::span<const std::string> words) {
    const char* const program = std::getenv("MCPP_BIN_OPENHAL_DISPLAY");
    return link::reach("OPENHAL_DISPLAY", "openhal-display", words, program ? program : "").and_then([](link::Provider provider) { return client::Displays::at(std::move(provider)); });
}

}  // namespace

UTest Program__DisplaysAreHadFromItOrItSaysWhyNot{"Program.DisplaysAreHadFromItOrItSaysWhyNot", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    const std::array<std::string, 1> words{"--parts=display,hosted"};
    const auto met = open(words);
    if (!met) {
        std::println("      {}", met.error());
        return expect(met.error().contains("windows")), void();
    }
    // Of what was given it states what it has: its displays are those it is asked for.
    expect((*met)->parts() == std::vector<std::string>{"hosted"});
}};

UTest Program__AWordItDoesNotKnowIsNoProvider{"Program.AWordItDoesNotKnowIsNoProvider", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    const std::array<std::string, 1> words{"--everything"};
    const auto met = open(words);
    expect(!met && !met.error().empty());
}};
