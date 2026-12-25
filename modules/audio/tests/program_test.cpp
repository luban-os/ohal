// The program `openhal-audio`, started as a program that wants sound starts it.
import std;
import mcpplibs.mtest;
import openhal.client.sound;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace std::chrono_literals;

UTest Program__SoundIsHadFromItOrItSaysWhyNot{"Program.SoundIsHadFromItOrItSaysWhyNot", tag{"audio"}, clause{"HAL-AUDIO-SYSTEM"}, [] {
    const std::array<std::string, 1> words{"--parts=play"};
    const auto met = client::Sound::open(words);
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
    const auto met = client::Sound::open(words);
    expect(!met && !met.error().empty());
}};
