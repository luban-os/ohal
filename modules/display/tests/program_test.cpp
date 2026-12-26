// The program `openhal-display`, started as a program that wants a display starts it. No window is opened here.
import std;
import mcpplibs.mtest;
import openhal.client.displays;

using namespace mcpplibs::mtest;
using namespace openhal;

UTest Program__DisplaysAreHadFromItOrItSaysWhyNot{"Program.DisplaysAreHadFromItOrItSaysWhyNot", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    const std::array<std::string, 1> words{"--parts=display,hosted"};
    const auto met = client::Displays::open({}, words);
    if (!met) {
        std::println("      {}", met.error());
        return expect(met.error().contains("windows")), void();
    }
    // Of what was given it states what it has: its displays are those it is asked for.
    expect((*met)->parts() == std::vector<std::string>{"hosted"});
}};

UTest Program__AWordItDoesNotKnowIsNoProvider{"Program.AWordItDoesNotKnowIsNoProvider", tag{"display"}, clause{"HAL-DISPLAY-WINDOWS"}, [] {
    const std::array<std::string, 1> words{"--everything"};
    const auto met = client::Displays::open({}, words);
    expect(!met && !met.error().empty());
}};
