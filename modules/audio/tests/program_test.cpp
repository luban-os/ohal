// The program `openhal-audio`, started as a program that wants sound starts it.
import std;
import mcpplibs.mtest;
import openhal.client.sound;
import openhal.link;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace std::chrono_literals;

namespace {

// From this workspace's program, which is built without what its tests ask for besides.
std::expected<std::shared_ptr<client::Sound>, std::string> open(std::span<const std::string> words) {
    const char* const program = std::getenv("MCPP_BIN_OPENHAL_AUDIO");
    return link::reach("OPENHAL_AUDIO", "openhal-audio", words, program ? program : "").and_then([](link::Provider provider) { return client::Sound::at(std::move(provider)); });
}

}  // namespace

UTest Program__SoundIsHadFromItOrItSaysWhyNot{"Program.SoundIsHadFromItOrItSaysWhyNot", tag{"audio"}, clause{"HAL-AUDIO-SYSTEM"}, [] {
    const std::array<std::string, 1> words{"--parts=play"};
    const auto met = open(words);
    if (!met) {
        std::println("      {}", met.error());
        return expect(met.error().contains("sound")), void();
    }
    // What was not given is not stated, nor what records.
    auto& sound = **met;
    expect(sound.parts() == std::vector<std::string>{"play"});
    std::this_thread::sleep_for(300ms);
    expect(std::ranges::all_of(sound.endpoints(), [](const auto& e) { return e.device.kind == Kind::AudioOutput; }));
}};

UTest Program__AWordItDoesNotKnowIsNoProvider{"Program.AWordItDoesNotKnowIsNoProvider", tag{"audio"}, clause{"HAL-AUDIO-SYSTEM"}, [] {
    const std::array<std::string, 1> words{"--loud"};
    const auto met = open(words);
    expect(!met && !met.error().empty());
}};
