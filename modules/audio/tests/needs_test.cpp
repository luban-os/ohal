// What an endpoint needs is found out once, and what lies at it goes by that and by its user.
import std;
import mcpplibs.mtest;
import openhal.audio.needs;

using namespace mcpplibs::mtest;
using namespace openhal::audio;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

struct Place {
    fs::path at = fs::temp_directory_path() / std::format("needs-{}", std::chrono::steady_clock::now().time_since_epoch().count());
    ~Place() {
        std::error_code none;
        fs::remove_all(at, none);
    }
};

}  // namespace

UTest Needs__WhatWasFoundOutIsKept{"Needs.WhatWasFoundOutIsKept", tag{"audio"}, clause{"HAL-AUDIO"}, [] {
    const Place place;
    Needs       one{place.at}, other{place.at}, alone;
    expect(one.of("a speaker") == 0ns && other.of("") == 0ns);
    one.lacked("a speaker", 5ms);
    expect(other.of("a speaker") == 10ms && other.of("another") == 0ns && alone.of("a speaker") == 0ns);
    other.lacked("a speaker", 2ms);     // less than is known
    expect(one.of("a speaker") == 10ms);
    other.lacked("a speaker", 30ms);    // and no more than helps
    expect(one.of("a speaker") == Needs::kMost);
    // Nothing else is there, and what somebody else wrote is not believed.
    expect(std::ranges::distance(fs::directory_iterator{place.at}) == 1);
    for (const auto& file : fs::directory_iterator{place.at}) std::ofstream{file.path()} << "999999999999";
    expect(one.of("a speaker") == Needs::kMost);
    for (const auto& file : fs::directory_iterator{place.at}) std::ofstream{file.path()} << "much";
    expect(one.of("a speaker") == 0ns);
    alone.lacked("it", 5ms);
    expect(alone.of("it") == 10ms);
}};

UTest Needs__ALongQuietStreamLetsTheNextHaveLess{"Needs.ALongQuietStreamLetsTheNextHaveLess", tag{"audio"}, clause{"HAL-AUDIO"}, [] {
    Needs all;
    all.lacked("it", 10ms);
    all.sufficed("it", 20ms, 30s);     // too short to say anything
    all.sufficed("it", 40ms, 10min);   // and with more than that
    expect(all.of("it") == 20ms);
    all.sufficed("it", 20ms, 2min);
    expect(all.of("it") == 15ms);
    all.sufficed("it", 2ms, 2min);     // one that had less: by a quarter at a time all the same
    expect(all.of("it") == 11'250us);
    all.sufficed("new", 20ms, 2min);
    expect(all.of("new") == 0ns);
}};

UTest Needs__AsMuchLiesAsItsUserLetsAndHasWritten{"Needs.AsMuchLiesAsItsUserLetsAndHasWritten", tag{"audio"}, clause{"HAL-AUDIO"}, [] {
    const auto needs = std::make_shared<Needs>();
    {
        Lies lies{needs, "it", 48000, 0};
        expect(lies.frames() == 120u);                                       // 2.5 ms: as little as there is
        expect(!lies.turns(0, 48000, 480));
        // Half a second may lie there: it is more, step by step, as long as it is written.
        expect(lies.turns(24000, 48000, 120) && lies.frames() == 240u);
        expect(!lies.turns(24000, 300, 120) && lies.frames() == 240u);
        for (int i = 0; i < 20; ++i) (void)lies.turns(24000, 48000, 120);
        expect(lies.frames() == 24000u);
        expect(lies.turns(480, 0, 120) && lies.frames() == 480u);            // and less at once
        expect(lies.lacked() && lies.frames() == 960u);
        expect(!lies.turns(480, 48000, 120) && lies.frames() == 960u);       // not less than it was found to need
    }
    {
        Lies coarse{needs, "a device of two periods at the least", 48000, 0};
        expect(coarse.lacked(960) && coarse.frames() == 1920u && !coarse.turns(0, 48000, 120));
    }
    Lies next{needs, "it", 44100, 0};
    expect(next.frames() == 882u) << next.frames();                          // nor does the next one try it
    Lies other{needs, "another", 48000, 480};
    expect(other.frames() == 480u);
    for (int i = 0; i < 5; ++i) (void)other.lacked();
    expect(other.frames() == 1920u && !other.lacked());
}};

// Who sleeps until a device says that it has room is never woken for nothing, and never sleeps while there is something to write: also where the device
// holds more than lies in its memory, as one of USB's does, for that is no room.
UTest Needs__WhoIsToldOfRoomWrites{"Needs.WhoIsToldOfRoomWrites", tag{"audio"}, clause{"HAL-AUDIO"}, [] {
    for (const auto& [period, room] : {std::pair{120u, 24000u}, {480u, 1440u}, {1024u, 2048u}, {441u, 22050u}}) {
        const Level level{period, room};
        for (std::uint32_t frames = 0; frames <= room + period; frames += 37) {
            const auto held = level.of(frames), at = level.told_at(held);
            expect(held % period == 0 && held >= 2 * period && held <= room) << held;
            expect(at > 0 && at <= room && level.wants(held, at - 1) == 0 && level.wants(held, at) >= period) << std::format("{} of {}, told at {}", held, room, at);
            expect(level.wants(held, room) == held && level.wants(held, at) + (room - at) <= held);
        }
    }
}};
