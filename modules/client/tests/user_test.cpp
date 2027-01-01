// What every client is made of (openhal.client.user): when it is told what came.
import std;
import mcpplibs.mtest;
import openhal.client.user;


using namespace mcpplibs::mtest;
using namespace openhal;
using namespace std::chrono_literals;

// A provider speaks as soon as it is reached. What is made of a user is told of it once it is whole, and not while its members are being made.
UTest Client__IsToldOnceItIsWhole{"Client.IsToldOnceItIsWhole", tag{"client"}, clause{"HAL-LINK"}, [] {
    std::atomic<bool> whole{false}, early{false};
    std::atomic<int>  told{0};
    struct Slow : client::User {
        Slow(link::Provider provider, std::atomic<bool>& whole, std::atomic<bool>& early, std::atomic<int>& told)
            : User{std::move(provider), [&] { early = early || !whole, ++told; }} {
            std::this_thread::sleep_for(50ms);    // as members that take a while
            whole = true;
        }
        using User::meet, User::heard, User::leave;
    };
    auto ends = link::End::pair();
    expect(fatal(ends.has_value()));
    expect(ends->second->send(wire::encode(provider::Common{provider::Hello{.protocol = provider::kProtocol, .parts = {"play"}}})));
    expect(ends->second->send(wire::encode(provider::Common{provider::Gone{1, "no more"}})));
    Slow user{{std::move(ends->first), nullptr}, whole, early, told};
    expect(!user.over() && !user.ended());
    const auto met = user.meet();
    expect(fatal(met.has_value())) << (met ? "" : met.error());
    expect(user.does("play") && user.heard(5s).has_value());
    for (const auto until = std::chrono::steady_clock::now() + 5s; told < 2 && std::chrono::steady_clock::now() < until;) std::this_thread::sleep_for(1ms);
    expect(!early && told >= 2);
    user.leave();
}};
