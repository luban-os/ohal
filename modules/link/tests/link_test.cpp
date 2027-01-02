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
// An inbox as it reads with a thread of its own, and as whoever waits at a bell reads it.
template <class F> void either_way(F each) {
    each(std::shared_ptr<Bell>{});
    each(std::make_shared<Bell>());
}
bool soon(auto what) {
    for (int i = 0; i < 1000 && !what(); ++i) std::this_thread::sleep_for(10ms);
    return what();
}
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
    either_way([](std::shared_ptr<Bell> bell) {
        auto ends = End::pair();
        expect(fatal(ends.has_value()));
        auto [mine, theirs] = *std::move(ends);
        std::jthread speaks{[end = mine](std::stop_token stop) { while (!stop.stop_requested() && end->send(bytes("again"))) {} }};
        {
            Inbox inbox{theirs, bell ? Woken{bell} : Woken{}};
            expect(inbox.wait(10s).has_value());
        }
        theirs.reset();
        speaks.request_stop();
    });
}};

UTest Link__WhatAnInboxTellsIsTheSameAtABell{"Link.WhatAnInboxTellsIsTheSameAtABell", tag{"link"}, clause{"HAL-LINK"}, [] {
    either_way([](std::shared_ptr<Bell> bell) {
        auto ends = End::pair();
        expect(fatal(ends.has_value()));
        auto [mine, theirs] = *std::move(ends);
        std::mutex  mutex;
        std::string seen;
        Inbox inbox{theirs, bell ? Woken{bell} : Woken{}, [&](const Received& r) { const std::lock_guard held{mutex}; seen += text(r.bytes); }};
        expect(!inbox.next().has_value() && !inbox.wait(20ms).has_value());
        // As many handles as one message has, and each is the file it was.
        std::vector<Held> handles;
        auto made = Shared::make(Shared::unit());
        expect(fatal(made.has_value()));
        (*made)->bytes()[5] = std::byte{9};
        std::vector<std::shared_ptr<Shared>> all(End::kMostHandles, *made);
        for (const auto& each : all) {
            auto one = Shared::make(Shared::unit());
            expect(fatal(one.has_value()));
            (*one)->bytes()[5] = each->bytes()[5];
            const auto to = End::pair();
            expect(fatal(to.has_value()));
            expect(to->first->send(bytes("file"), std::span(&(*one)->file(), 1)));
            handles.push_back(std::move(to->second->receive()->handles[0]));
        }
        expect(mine->send(bytes("eight"), handles));
        for (int i = 0; i < 100; ++i) mine->send(bytes(std::to_string(i % 10)));
        const auto first = inbox.wait(10s);
        expect(fatal(first.has_value()));
        expect(text(first->bytes) == "eight" && first->handles.size() == End::kMostHandles);
        for (const auto& handle : first->handles) {
            const auto it = Shared::map(handle, Shared::unit(), false);
            expect(it && (*it)->bytes()[5] == std::byte{9});
        }
        for (int i = 0; i < 100; ++i) {
            const auto got = inbox.wait(10s);
            expect(fatal(got.has_value()));
            expect(text(got->bytes) == std::to_string(i % 10));
        }
        expect(seen.starts_with("eight01234") && seen.size() == 105);
        // It is over once all that came was taken, and not before.
        mine->send(bytes("last"));
        mine.reset();
        if (bell) while (!inbox.ended()) bell->wait(now() + 10'000'000'000);
        expect(soon([&] { return inbox.ended(); }) && !inbox.over());
        expect(inbox.wait(10s).has_value() && inbox.over() && !inbox.wait(10s).has_value());
    });
}};

UTest Link__OneThreadWaitsForAll{"Link.OneThreadWaitsForAll", tag{"link"}, clause{"HAL-LINK"}, [] {
    const auto bell = std::make_shared<Bell>();
    auto one = End::pair(), other = End::pair();
    expect(fatal(one.has_value() && other.has_value()));
    Inbox first{one->second, bell}, second{other->second, bell};
    std::atomic<bool> told{false};
    std::jthread others{[&, a = one->first, b = other->first] {
        a->send(bytes("a"));
        std::this_thread::sleep_for(20ms);
        b->send(bytes("b"));
        std::this_thread::sleep_for(20ms);
        told = true;
        bell->ring();
    }};
    std::string come;
    for (const auto until = now() + 10'000'000'000; now() < until;) {
        for (auto* inbox : {&first, &second})
            while (const auto got = inbox->next()) come += text(got->bytes);
        if (told) come += '!';
        if (told) break;
        bell->wait(until);
    }
    expect(come == "ab!") << come;
}};

UTest Link__ARingIsNotLost{"Link.ARingIsNotLost", tag{"link"}, clause{"HAL-LINK"}, [] {
    Bell       bell;
    const auto waits = [&](std::chrono::nanoseconds most) {
        const auto from = now();
        bell.wait(from + static_cast<std::uint64_t>(most.count()));
        return std::chrono::nanoseconds{now() - from};
    };
    bell.ring(), bell.ring(), bell.ring();    // while nobody waits
    expect(waits(10s) < 5s) << "one that came before the wait ends it";
    expect(waits(50ms) >= 49ms) << "and many are one";
    bell.wait(now());    // what is due already is not waited for
    std::atomic<int> rung{0}, heard{0};
    std::jthread rings{[&](std::stop_token stop) { while (!stop.stop_requested()) { if (heard == rung) ++rung, bell.ring(); else std::this_thread::yield(); } }};
    for (const auto until = now() + 20'000'000'000; heard < 20'000 && now() < until; heard = rung.load())
        if (heard == rung) bell.wait(until);
    expect(heard >= 20'000) << std::format("{} rings heard: each came while the one before was being heard", heard.load());
    rings.request_stop();
}};

// Who only asks, and never waits, has what came all the same; and a ring that is found by asking, or while one connection is waited for, is there
// for who waits.
UTest Link__WhoOnlyAsksHasWhatCame{"Link.WhoOnlyAsksHasWhatCame", tag{"link"}, clause{"HAL-LINK"}, [] {
    const auto bell = std::make_shared<Bell>();
    auto       ends = End::pair();
    expect(fatal(ends.has_value()));
    Inbox      inbox{ends->first, bell};
    const auto asks = [&]() -> std::optional<Received> {
        for (int i = 0; i < 1000; ++i, std::this_thread::sleep_for(1ms))
            if (auto received = inbox.next()) return received;
        return std::nullopt;
    };
    for (int n = 1; n <= 20; ++n) {
        const std::vector<std::byte> said(static_cast<std::size_t>(n), std::byte{7});
        expect(ends->second->send(said));
        const auto received = asks();
        expect(fatal(received && received->bytes == said)) << n;
    }
    const auto at_once = [&] {
        const auto began = std::chrono::steady_clock::now();
        bell->wait(now() + 5'000'000'000);
        return std::chrono::steady_clock::now() - began < 3s;
    };
    bell->ring();
    for (int i = 0; i < 5; ++i) expect(!inbox.next());
    expect(at_once()) << "a ring is not taken by who asks";
    bell->ring();
    expect(!inbox.wait(20ms));
    expect(at_once()) << "nor by who waits for one connection";
    ends->second.reset();
    for (int i = 0; i < 1000 && !inbox.over(); ++i, std::this_thread::sleep_for(1ms)) (void)inbox.next();
    expect(inbox.over());
}};

// Of several connections at one bell each is asked in its turn. What one is asked for brings what came by the others as well: whoever waits after
// that is not left waiting for what has come already, a word or an end.
UTest Link__WhatCameByAnotherIsNotWaitedFor{"Link.WhatCameByAnotherIsNotWaitedFor", tag{"link"}, clause{"HAL-LINK"}, [] {
    const auto bell = std::make_shared<Bell>();
    auto       one = End::pair(), other = End::pair();
    expect(fatal(one.has_value() && other.has_value()));
    Inbox      first{one->first, bell}, second{other->first, bell};
    const auto at_once = [&] {
        const auto began = std::chrono::steady_clock::now();
        bell->wait(now() + 5'000'000'000);
        return std::chrono::steady_clock::now() - began < 3s;
    };
    const std::vector<std::byte> word(3, std::byte{7});
    for (int i = 0; i < 20; ++i) {
        expect(!first.next());
        expect(one->second->send(word));
        for (int n = 0; n < 20; ++n, std::this_thread::sleep_for(100us)) expect(!second.next());
        expect(fatal(at_once())) << "what came by the first while the second was asked" << i;
        const auto received = first.next();
        expect(fatal(received && received->bytes == word)) << i;
    }
    expect(!first.next());
    one->second.reset();
    for (int n = 0; n < 1000 && !first.ended(); ++n, std::this_thread::sleep_for(1ms)) expect(!second.next());
    expect(first.over() && at_once()) << "that the first has ended";
    other->second.reset();
    for (int n = 0; n < 1000 && !second.ended(); ++n, std::this_thread::sleep_for(1ms)) expect(!second.next());
    expect(second.over() && at_once()) << "and that one's own has";
}};

UTest Link__AnEndEndsWhoWaits{"Link.AnEndEndsWhoWaits", tag{"link"}, clause{"HAL-LINK"}, [] {
    either_way([](std::shared_ptr<Bell> bell) {
        const auto woken = [&] { return bell ? Woken{bell} : Woken{}; };
        const auto ends_soon = [&](std::shared_ptr<End> end, std::string_view what) {
            Inbox      inbox{std::move(end), woken()};
            const auto from = now();
            expect(!inbox.wait(20s).has_value() && inbox.over() && now() - from < 10'000'000'000) << what;
        };
        {
            auto ends = End::pair();
            ends->first.reset();
            ends_soon(ends->second, "one whose other side was gone before anybody asked");
        }
        {
            auto ends = End::pair();
            std::jthread lets_go{[end = ends->second] { std::this_thread::sleep_for(30ms), end->shut(); }};
            ends_soon(ends->second, "one that is shut by another thread");
        }
        {
            auto ends = End::pair();
            ends->second->shut();
            ends_soon(ends->second, "one that was shut before");
        }
        {
            auto ends = End::pair();
            ends->first->send(std::vector<std::byte>(End::kMostBytes + 1000));
            ends_soon(ends->second, "one that says more than a message holds");
        }
    });
}};

// What a queue was asked for it may still write when who asked is gone: with a message under way, with handles in it, again and again.
UTest Link__WhoAskedMayBeGone{"Link.WhoAskedMayBeGone", tag{"link"}, clause{"HAL-LINK"}, [] {
    const auto bell = std::make_shared<Bell>();
    auto made = Shared::make(Shared::unit());
    expect(fatal(made.has_value()));
    for (int i = 0; i < 300; ++i) {
        auto ends = End::pair();
        expect(fatal(ends.has_value()));
        {
            Inbox inbox{ends->second, bell};
            if (i % 3 != 0) ends->first->send(bytes("late"), std::span(&(*made)->file(), 1));
        }
        if (i % 2) ends->second.reset();
        if (i % 5 == 0) bell->wait(now());
        ends->first->send(bytes("later"));
    }
    for (int i = 0; i < 400; ++i) bell->wait(now());
    auto last = End::pair();
    Inbox inbox{last->second, bell};
    last->first->send(bytes("still"));
    const auto got = inbox.wait(10s);
    expect(got && text(got->bytes) == "still");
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
