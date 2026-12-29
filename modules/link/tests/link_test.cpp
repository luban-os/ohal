// openhal.link: messages with handles, shared memory, and the two ways to a provider.
import std;
import mcpplibs.mtest;
import openhal.link;

using namespace mcpplibs::mtest;
using namespace openhal::link;
using namespace std::chrono_literals;

namespace {
std::vector<std::byte> bytes(std::string_view s) {
    const auto b = std::as_bytes(std::span(s));
    return {b.begin(), b.end()};
}
std::string text(std::span<const std::byte> b) { return {reinterpret_cast<const char*>(b.data()), b.size()}; }
}  // namespace

UTest Link__AMessageArrivesWholeWithMemoryBothSee{"Link.AMessageArrivesWholeWithMemoryBothSee", tag{"link"}, clause{"HAL-LINK"}, [] {
    auto ends = End::pair();
    expect(fatal(ends.has_value()));
    auto [mine, theirs] = *std::move(ends);
    auto made = Shared::make(Shared::unit() * 2);
    expect(fatal(made.has_value()));
    expect(mine->send(bytes("one"), std::span(&(*made)->file(), 1)));
    expect(mine->send(bytes("two")));
    auto first = theirs->receive();
    expect(fatal((first && first->handles.size() == 1)));
    expect(text(first->bytes) == "one");
    auto seen = Shared::map(first->handles[0], Shared::unit() * 2);
    expect(fatal(seen.has_value()));
    (*made)->bytes()[Shared::unit()] = std::byte{7};
    expect(std::to_integer<int>((*seen)->bytes()[Shared::unit()]) == 7);
    expect(!Shared::map(first->handles[0], Shared::unit() * 3).has_value());    // less than was said
    expect(!Shared::map(Held{}, 4096).has_value());
    const auto second = theirs->receive();
    expect((second && text(second->bytes) == "two" && second->handles.empty()));
    mine.reset();
    expect(!theirs->receive().has_value());
}};

// Memory that came from one is given to the next, though it was read here meanwhile; on every system, also where it had to be mapped for that.
UTest Link__AKeptMemoryIsHandedOn{"Link.AKeptMemoryIsHandedOn", tag{"link"}, clause{"HAL-LINK"}, [] {
    auto one = End::pair(), other = End::pair();
    expect(fatal(one.has_value() && other.has_value()));
    auto made = Shared::make(Shared::unit());
    expect(fatal(made.has_value()));
    (*made)->bytes()[3] = std::byte{7};
    expect(one->first->send(bytes("here"), std::span(&(*made)->file(), 1)));
    auto came = one->second->receive();
    expect(fatal((came && came->handles.size() == 1)));
    const auto kept = Shared::keep(std::move(came->handles[0]), Shared::unit());
    expect(fatal(kept.has_value()));
    std::array<std::byte, 4> read{};
    expect((*kept)->read(0, read) && read[3] == std::byte{7});
    for (int i = 0; i < 2; ++i) {
        expect(other->first->send(bytes("there"), std::span(&(*kept)->file(), 1)));
        const auto next = other->second->receive();
        expect(fatal((next && next->handles.size() == 1)));
        const auto seen = Shared::map(next->handles[0], Shared::unit(), false);
        expect((seen && (*seen)->bytes()[3] == std::byte{7}));
    }
}};

UTest Link__AnInboxGathersWhatComes{"Link.AnInboxGathersWhatComes", tag{"link"}, clause{"HAL-LINK"}, [] {
    auto ends = End::pair();
    expect(fatal(ends.has_value()));
    auto [mine, theirs] = *std::move(ends);
    std::atomic<int> woken{0};
    Inbox inbox{theirs, [&] { ++woken; }};
    expect(!inbox.next().has_value());
    expect(!inbox.wait(20ms).has_value());
    for (int i = 0; i < 100; ++i) mine->send(bytes(std::to_string(i)));
    for (int i = 0; i < 100; ++i) {
        const auto got = inbox.wait(10s);
        expect(fatal(got.has_value()));
        expect(text(got->bytes) == std::to_string(i));
    }
    expect(!inbox.over());
    mine.reset();
    expect(!inbox.wait(10s).has_value());
    expect(inbox.over());
    for (int i = 0; i < 1000 && woken < 101; ++i) std::this_thread::sleep_for(10ms);    // it is called after what it tells of
    expect(woken >= 101);
}};

UTest Link__WhatComesIsSeenBeforeItIsTaken{"Link.WhatComesIsSeenBeforeItIsTaken", tag{"link"}, clause{"HAL-LINK"}, [] {
    auto ends = End::pair();
    expect(fatal(ends.has_value()));
    auto [mine, theirs] = *std::move(ends);
    std::mutex               mutex;
    std::vector<std::string> seen;
    Inbox inbox{theirs, {}, [&](const Received& r) { const std::lock_guard held{mutex}; seen.push_back(text(r.bytes)); }};
    const auto sees = [&] { const std::lock_guard held{mutex}; return seen; };
    mine->send(bytes("one")), mine->send(bytes("two"));
    // Nobody takes anything, and both are seen.
    for (int i = 0; i < 1000 && sees().size() < 2; ++i) std::this_thread::sleep_for(10ms);
    expect((sees() == std::vector<std::string>{"one", "two"}));
    const auto got = inbox.wait(10s);
    expect((got && text(got->bytes) == "one"));
    // The other side goes while something has not been taken.
    mine.reset();
    for (int i = 0; i < 1000 && !inbox.ended(); ++i) std::this_thread::sleep_for(10ms);
    expect(inbox.ended() && !inbox.over());
}};

UTest Link__AnInboxNobodyHearsEnds{"Link.AnInboxNobodyHearsEnds", tag{"link"}, clause{"HAL-LINK"}, [] {
    auto ends = End::pair();
    expect(fatal(ends.has_value()));
    auto [mine, theirs] = *std::move(ends);
    std::jthread speaks{[end = mine](std::stop_token stop) { while (!stop.stop_requested() && end->send(bytes("again"))) {} }};
    {
        Inbox inbox{theirs};
        expect(inbox.wait(10s).has_value());
    }
    theirs.reset();
    speaks.request_stop();
}};

UTest Link__AProviderIsFoundByItsNameWhateverItIs{"Link.AProviderIsFoundByItsNameWhateverItIs", tag{"link"}, clause{"HAL-LINK"}, [] {
    namespace fs = std::filesystem;
    const auto at = fs::temp_directory_path() / std::format("openhal-link-{:x}", std::random_device{}());
    const std::array in{at / "first", at / "second"};
    for (const auto& directory : in) fs::create_directories(directory);
    fs::create_directories(in[0] / "one");    // no program
    for (const auto* file : {"first/two.oke", "second/one.oke", "second/two", "second/three.exe"}) std::ofstream{at / file} << "a program\n";
    expect(program_in(in, "one") == in[1] / "one.oke" && program_in(in, "two") == in[0] / "two.oke" && program_in(in, "three") == in[1] / "three.exe");
    expect(program_in(in, "four").empty());
    std::error_code ignored;
    fs::remove_all(at, ignored);
}};

UTest Link__AProviderThatIsMissingIsSaidToBe{"Link.AProviderThatIsMissingIsSaidToBe", tag{"link"}, clause{"HAL-LINK"}, [] {
    expect(!meet("no-directory-in-this").has_value());
    const auto met = meet((std::filesystem::temp_directory_path() / "openhal-link-nobody" / "at").string());
    expect(fatal(!met.has_value()));
    expect(met.error().contains("nobody listens"));
    const auto none = reach("OPENHAL_LINK_TEST", "openhal-no-such-provider");
    expect(fatal(!none.has_value()));
    expect(none.error().contains("openhal-no-such-provider"));
}};
