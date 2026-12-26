// openhal.virtio.render driven as a guest's driver drives it, with a pretended provider for each context and a pretended machine
// that places memory: what each is told, that a fence and memory of an object are waited for, what is refused, that nothing
// stays after a reset, and random input with a fixed seed.
import std;
import mcpplibs.mtest;
import openhal.conformance;
import openhal.conformance.machine;
import openhal.machine;
import openhal.gpu;
import openhal.virtio;
import openhal.virtio.render;
import openhal.virtio.harness;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::virtio::harness;
using namespace std::chrono_literals;

namespace {

constexpr std::uint64_t kAddress = 1ull << 40, kAddresses = 1u << 20;

// What the providers of a machine were told, and the machine: shared by every thread that has a part in it.
struct World {
    struct Program {    // one conversation
        std::vector<gpu::Message>                 told;
        std::vector<std::uintptr_t>               files;
        virtio::Cards::Heard                      says;
        bool                                      over { false };
    };
    std::mutex                                                   mutex;
    std::vector<std::shared_ptr<Program>>                        programs;
    std::map<std::uint64_t, std::pair<std::uintptr_t, std::uint64_t>> placed;
    std::atomic<int>                                             files { 0 };    // that are open
    std::uintptr_t                                               last_file { 100 };
    bool                                                         signals { true }, lends { true }, places { true };

    virtio::File file() {
        ++files;
        return {new std::uintptr_t(++last_file), [this](const std::uintptr_t* f) { --files; delete f; }};
    }
    // Answers as a provider does, where it is not told to keep quiet; from another thread, as it is.
    void answer(const std::shared_ptr<Program>& program, const gpu::Message& message) {
        std::optional<gpu::Message> with;
        virtio::File                carried;
        if (const auto* fence = std::get_if<gpu::Fence>(&message); fence && signals) with = gpu::Signalled{fence->timeline, fence->number};
        if (const auto* lend = std::get_if<gpu::Lend>(&message); lend && lends) {
            if (lend->object == 666) with = gpu::Kept{lend->memory, "no such object"};
            else with = gpu::Lent{lend->memory, 16384}, carried = file();
        }
        if (with) std::thread([says = program->says, with, carried] { says(with, carried); }).join();
    }
    virtio::Cards cards() {
        struct Speaking final : virtio::Conversation {
            World&                   world;
            std::shared_ptr<Program> program;
            Speaking(World& w, std::shared_ptr<Program> p) : world(w), program(std::move(p)) {}
            ~Speaking() override {
                const std::lock_guard lock(world.mutex);
                program->over = true;
            }
            void say(const gpu::Message& message, std::uintptr_t file) override {
                const std::lock_guard lock(world.mutex);
                program->told.push_back(message);
                program->files.push_back(file);
                world.answer(program, message);
            }
        };
        return {.takes = {.format = 1, .registry = 0x404165, .extensions = {15, 384, 385}},
                .meet = [this](virtio::Cards::Heard heard) -> std::unique_ptr<virtio::Conversation> {
                    const std::lock_guard lock(mutex);
                    auto program = std::make_shared<Program>();
                    program->says = std::move(heard);
                    programs.push_back(program);
                    return std::make_unique<Speaking>(*this, program);
                },
                .memory = [this](std::uint64_t) {
                    const std::lock_guard lock(mutex);
                    return file();
                }};
    }
    machine::Window window() {
        return {.address = kAddress, .bytes = kAddresses,
                .place = [this](std::uint64_t at, std::uintptr_t f, std::uint64_t bytes, machine::Window::Done done) {
                    const std::lock_guard lock(mutex);
                    if (places) placed[at] = {f, bytes};
                    done(places);
                },
                .withdraw = [this](std::uint64_t at, machine::Window::Done done) {
                    const std::lock_guard lock(mutex);
                    done(placed.erase(at) == 1);
                }};
    }
    template <class M> std::vector<M> told(std::size_t program) {
        const std::lock_guard lock(mutex);
        std::vector<M> out;
        for (const auto& m : programs.at(program)->told)
            if (const auto* is = std::get_if<M>(&m)) out.push_back(*is);
        return out;
    }
    bool until(const std::function<bool()>& holds) {
        for (int i = 0; i < 5000; ++i) {
            {
                const std::lock_guard lock(mutex);
                if (holds()) return true;
            }
            std::this_thread::sleep_for(1ms);
        }
        return false;
    }
};

machine::Device& in(World& world, virtio::Render& render) {
    render.window(world.window());
    return render;
}

// A guest's driver of the card: a command's bytes, and its response.
struct Driver : Guest {
    World&        world;
    std::uint32_t slot { 0 };

    Driver(World& w, virtio::Render& render) : Guest(in(w, render)), world(w) { start(2); }

    struct Response {
        std::uint32_t type { 0 }, flags { 0 }, context { 0 };
        std::uint64_t fence { 0 };
        std::uint64_t at { 0 };    // of what follows the header
    };
    // Offers a command; where its response will be.
    std::uint64_t offer(std::uint32_t type, std::uint32_t context, std::initializer_list<std::uint32_t> words, std::uint64_t fence = 0, std::uint32_t timeline = 0) {
        const std::uint64_t at = 0x80000 + 0x1000 * (slot++ % 16), response = at + 0x800;
        std::ranges::fill(memory().subspan(at, 0x1000), std::byte{0});
        put(at, type, 4);
        put(at + 4, fence ? 3 : 0, 4);
        put(at + 8, fence, 8);
        put(at + 16, context, 4);
        put(at + 20, timeline, 1);
        std::uint64_t to = at + 24;
        for (const auto w : words) put(to, w, 4), to += 4;
        add(0, {{at, static_cast<std::uint32_t>(to - at), false}, {response, 0x400, true}});
        kick(0);
        return response;
    }
    std::size_t returned() const { return static_cast<std::size_t>(seen[0]); }
    bool arrives(std::uint64_t response) {
        for (int i = 0; i < 5000; ++i) {
            if (get(response, 4)) return true;
            std::this_thread::sleep_for(1ms);
        }
        return false;
    }
    Response read(std::uint64_t at) {
        if (!arrives(at)) return {};
        // The used ring's index is written after the response.
        std::this_thread::sleep_for(1ms);
        return {static_cast<std::uint32_t>(get(at, 4)), static_cast<std::uint32_t>(get(at + 4, 4)), static_cast<std::uint32_t>(get(at + 16, 4)), get(at + 8, 8), at + 24};
    }
    Response command(std::uint32_t type, std::uint32_t context, std::initializer_list<std::uint32_t> words, std::uint64_t fence = 0, std::uint32_t timeline = 0) {
        return read(offer(type, context, words, fence, timeline));
    }
    std::uint32_t blob(std::uint32_t id, std::uint32_t context, std::uint32_t object, std::uint32_t bytes) {
        return command(0x10c, context, {id, 2, 1, 0, object, 0, bytes, 0}).type;
    }
};

constexpr std::uint32_t kDone = 0x1100, kUnspecified = 0x1200, kNoMemory = 0x1201, kNoResource = 0x1203, kNoContext = 0x1204, kWrong = 0x1205;

}  // namespace

UTest Render__SaysWhatItsProvidersTake{"Render.SaysWhatItsProvidersTake", tag{"virtio"}, clause{"HAL-VIRTIO-GPU"}, [] {
    World          world;
    virtio::Render render(world.cards(), kAddresses);
    expect(eq(render.describe().shared, kAddresses));
    {
        const auto report = conformance::check_device(render);
        expect(report.ok()) << told(report);
    }
    Driver guest(world, render);
    // Where the addresses are, for the region the driver asks after, and that there is no other.
    guest.write_register(0xac, 1);
    expect(eq(guest.read_register(0xb0), std::uint32_t{kAddresses}) and eq(guest.read_register(0xb4), 0u) and eq(guest.read_register(0xb8), 0u)
           and eq(guest.read_register(0xbc), 1u << 8));
    guest.write_register(0xac, 0);
    expect(eq(guest.read_register(0xb0), ~0u) and eq(guest.read_register(0xb4), ~0u));
    expect(eq(guest.read_register(0x108), 0u) and eq(guest.read_register(0x10c), 1u));    // no screen, one set

    const auto info = guest.command(0x108, 0, {0, 0});
    expect(eq(info.type, 0x1102u) and eq(guest.get(info.at, 4), 4u) and eq(guest.get(info.at + 4, 4), 0u) and eq(guest.get(info.at + 8, 4), 160u));
    const auto set = guest.command(0x109, 0, {4, 0});
    expect(eq(set.type, 0x1103u) and eq(guest.get(set.at, 4), 1u) and eq(guest.get(set.at + 4, 4), 0x404165u) and eq(guest.get(set.at + 16, 4), 1u));
    expect(eq(guest.get(set.at + 20, 4), 1u << 15 | 1u) and eq(guest.get(set.at + 20 + 4 * 12, 4), 3u));
    expect(eq(guest.get(set.at + 148, 4), 1u) and eq(guest.get(set.at + 152, 4), 1u) and eq(guest.get(set.at + 156, 4), 0u));
    expect(eq(guest.command(0x108, 0, {1, 0}).type, kWrong) and eq(guest.command(0x109, 0, {2, 0}).type, kWrong));
}};

UTest Render__AContextHasAProviderOfItsOwn{"Render.AContextHasAProviderOfItsOwn", tag{"virtio"}, clause{"HAL-VIRTIO-GPU"}, [] {
    World world;
    {
        virtio::Render render(world.cards(), kAddresses);
        Driver         guest(world, render);
        expect(eq(guest.command(0x200, 1, {0, 4}).type, kDone) and eq(guest.command(0x200, 2, {0, 4}).type, kDone));
        expect(eq(guest.command(0x207, 2, {8, 0, 11, 22}).type, kDone));
        const auto first = world.told<gpu::Commands>(0), second = world.told<gpu::Commands>(1);
        expect(first.empty() and eq(second.size(), 1u));
        expect(eq(second.at(0).bytes.size(), 8u) and second.at(0).bytes[0] == std::byte{11} and second.at(0).bytes[4] == std::byte{22});

        // Memory of no object: a file of the machine's, given to whom it is attached, and placed where the guest maps it.
        world.signals = false;
        const auto made = guest.offer(0x10c, 1, {7, 2, 1, 0, 0, 0, 8192, 0});
        // It is there for its program when the provider has read of it, and not before: a ring names it at once.
        expect(world.until([&] { return !world.programs[0]->told.empty() && std::holds_alternative<gpu::Fence>(world.programs[0]->told.back()); }));
        std::this_thread::sleep_for(20ms);
        expect(eq(guest.get(made, 4), 0u));
        world.programs[0]->says(gpu::Signalled{0, world.told<gpu::Fence>(0).back().number}, nullptr);
        expect(eq(guest.read(made).type, kDone));
        world.signals = true;
        expect(eq(guest.command(0x202, 1, {7, 0}).type, kDone) and eq(guest.command(0x202, 2, {7, 0}).type, kDone));
        const auto given = world.told<provider::Memory>(0), also = world.told<provider::Memory>(1);
        expect(eq(given.size(), 1u) and eq(also.size(), 1u) and eq(given.at(0).memory, 7u) and eq(given.at(0).bytes, 8192u));
        const auto mapped = guest.command(0x208, 0, {7, 0, 0x3000, 0});
        expect(eq(mapped.type, 0x1106u) and eq(guest.get(mapped.at, 4), 1u));    // as ordinary memory
        expect(eq(world.placed.size(), 1u) and world.placed.at(kAddress + 0x3000) == std::pair(world.programs[0]->files.at(0), std::uint64_t{8192}));
        expect(eq(guest.command(0x208, 0, {7, 0, 0x8000, 0}).type, kWrong));     // it is seen once
        expect(eq(guest.command(0x203, 1, {7, 0}).type, kDone));
        expect(eq(world.told<provider::Forget>(0).size(), 1u) and world.told<provider::Forget>(1).empty());
        expect(eq(guest.command(0x209, 0, {7, 0}).type, kDone) and world.placed.empty());
        expect(eq(guest.command(0x209, 0, {7, 0}).type, kWrong));
        expect(eq(guest.command(0x208, 0, {7, 0, 0, 0}).type, 0x1106u));
        expect(eq(guest.command(0x102, 0, {7, 0}).type, kDone) and world.placed.empty() and eq(world.files.load(), 0));
        expect(eq(world.told<provider::Forget>(1).size(), 1u));

        expect(eq(guest.command(0x201, 1, {}).type, kDone) and world.programs[0]->over and !world.programs[1]->over);
        expect(eq(guest.command(0x207, 1, {0, 0}).type, kNoContext));
    }
    expect(world.programs[1]->over);
}};

UTest Render__MemoryOfAnObjectIsWaitedForInOrder{"Render.MemoryOfAnObjectIsWaitedForInOrder", tag{"virtio"}, clause{"HAL-VIRTIO-GPU"}, [] {
    World          world;
    virtio::Render render(world.cards(), kAddresses);
    Driver         guest(world, render);
    guest.command(0x200, 1, {0, 4});
    world.lends = false;
    // The driver of a kernel maps it before it has heard that it is there.
    const auto made = guest.offer(0x10c, 1, {9, 2, 1, 0, 55, 0, 8192, 0}), mapped = guest.offer(0x208, 0, {9, 0, 0, 0});
    expect(world.until([&] { return !world.programs[0]->told.empty() && std::holds_alternative<gpu::Lend>(world.programs[0]->told.back()); }));
    std::this_thread::sleep_for(20ms);
    expect(eq(guest.get(made, 4), 0u) and eq(guest.get(mapped, 4), 0u));
    const auto asked = world.told<gpu::Lend>(0);
    expect(eq(asked.size(), 1u) and eq(asked.at(0).object, 55u) and eq(asked.at(0).memory, 9u));
    world.programs[0]->says(gpu::Lent{8, 16384}, nullptr);    // of another
    world.programs[0]->says(gpu::Lent{9, 16384}, world.file());
    expect(eq(guest.read(made).type, kDone) and eq(guest.read(mapped).type, 0x1106u));
    // Of a larger file as much as the guest asked for; and its own provider has it already.
    expect(eq(world.placed.at(kAddress).second, 8192u));
    expect(eq(guest.command(0x202, 1, {9, 0}).type, kDone) and world.told<provider::Memory>(0).empty());

    world.lends = true;
    expect(eq(guest.blob(10, 1, 666, 4096), kNoMemory));      // it says that there is none
    expect(eq(guest.blob(11, 1, 5, 32768), kNoMemory));       // it is shorter than was asked for
    expect(eq(world.files.load(), 1) and eq(world.told<provider::Forget>(0).size(), 1u));
    // A provider that goes while it is waited for.
    world.lends = false;
    const auto never = guest.offer(0x10c, 1, {12, 2, 1, 0, 55, 0, 8192, 0});
    expect(world.until([&] { return std::holds_alternative<gpu::Lend>(world.programs[0]->told.back()); }));
    world.programs[0]->says(std::nullopt, nullptr);
    expect(eq(guest.read(never).type, kUnspecified) and eq(guest.command(0x207, 1, {0, 0}).type, kUnspecified));
}};

UTest Render__AFenceIsAnsweredWhenItIsSignalled{"Render.AFenceIsAnsweredWhenItIsSignalled", tag{"virtio"}, clause{"HAL-VIRTIO-GPU"}, [] {
    World          world;
    virtio::Render render(world.cards(), kAddresses);
    Driver         guest(world, render);
    guest.command(0x200, 1, {0, 4});
    const auto at_once = guest.command(0x207, 1, {4, 0, 1}, 77, 3);
    expect(eq(at_once.type, kDone) and eq(at_once.fence, 77u) and eq(at_once.flags, 3u) and eq(at_once.context, 1u));
    expect(eq(world.told<gpu::Fence>(0).at(0).timeline, 3u));

    world.signals = false;
    const auto one = guest.offer(0x207, 1, {0, 0}, 78, 3), two = guest.offer(0x207, 1, {0, 0}, 79, 4);
    expect(eq(guest.command(0x108, 0, {0, 0}).type, 0x1102u));    // which holds back nothing
    expect(world.until([&] { return std::ranges::count_if(world.programs[0]->told, [](const auto& m) { return std::holds_alternative<gpu::Fence>(m); }) == 3; }));
    expect(eq(guest.get(one, 4), 0u) and eq(guest.get(two, 4), 0u));
    const auto asked = world.told<gpu::Fence>(0);
    world.programs[0]->says(gpu::Signalled{4, asked.at(2).number}, nullptr);
    expect(eq(guest.read(two).fence, 79u) and eq(guest.get(one, 4), 0u));
    // Whoever waits for a provider that has gone is told so, and its fence is signalled.
    world.programs[0]->says(provider::Ended{"a wrong command"}, nullptr);
    const auto last = guest.read(one);
    expect(eq(last.type, kUnspecified) and eq(last.fence, 78u) and eq(last.flags, 3u));
}};

UTest Render__WhatNamesNothingIsRefused{"Render.WhatNamesNothingIsRefused", tag{"virtio"}, clause{"HAL-VIRTIO-GPU"}, [] {
    World          world;
    virtio::Render render(world.cards(), kAddresses);
    Driver         guest(world, render);
    expect(eq(guest.command(0x200, 0, {0, 4}).type, kNoContext) and eq(guest.command(0x200, 1, {0, 2}).type, kWrong));
    expect(eq(guest.command(0x200, 1, {0, 4}).type, kDone) and eq(guest.command(0x200, 1, {0, 4}).type, kNoContext));
    expect(eq(guest.blob(0, 1, 0, 4096), kNoResource) and eq(guest.blob(1, 1, 0, 4097), kWrong) and eq(guest.blob(1, 1, 0, 0), kWrong));
    expect(eq(guest.blob(1, 1, 0, kAddresses + 4096), kNoMemory) and eq(guest.blob(1, 9, 5, 4096), kNoContext));
    expect(eq(guest.command(0x10c, 1, {1, 1, 1, 0, 0, 0, 4096, 0}).type, kWrong));    // memory of the guest's
    expect(eq(guest.blob(1, 1, 0, kAddresses - 4096), kDone) and eq(guest.blob(1, 1, 0, 4096), kNoResource) and eq(guest.blob(2, 1, 0, 8192), kNoMemory));
    expect(eq(guest.blob(2, 1, 0, 4096), kDone));
    expect(eq(guest.command(0x208, 0, {1, 0, 8192, 0}).type, kWrong) and eq(guest.command(0x208, 0, {1, 0, 100, 0}).type, kWrong)
           and eq(guest.command(0x208, 0, {1, 0, 0xfffff000, 0xffffffff}).type, kWrong) and eq(guest.command(0x208, 0, {3, 0, 0, 0}).type, kNoResource));
    world.places = false;
    expect(eq(guest.command(0x208, 0, {1, 0, 0, 0}).type, kWrong));
    expect(eq(guest.command(0x202, 5, {1, 0}).type, kNoContext) and eq(guest.command(0x202, 1, {5, 0}).type, kNoResource));
    expect(eq(guest.command(0x207, 1, {100, 0, 1}).type, kWrong) and eq(guest.command(0x207, 5, {0, 0}).type, kNoContext));
    expect(eq(guest.command(0x100, 0, {}).type, kWrong) and eq(guest.command(0x101, 0, {1, 1, 8, 8}).type, kWrong));
    for (std::uint32_t c = 2; c <= virtio::Render::kContexts; ++c) expect(eq(guest.command(0x200, c, {0, 4}).type, kDone)) << c;
    expect(eq(guest.command(0x200, 1000, {0, 4}).type, kNoMemory));
}};

UTest Render__NothingStaysAfterAReset{"Render.NothingStaysAfterAReset", tag{"virtio"}, clause{"HAL-VIRTIO-GPU"}, [] {
    World          world;
    virtio::Render render(world.cards(), kAddresses);
    Driver         guest(world, render);
    for (std::size_t round = 0; round < 3; ++round) {
        world.signals = world.lends = true;
        expect(eq(guest.command(0x200, 1, {0, 4}).type, kDone));
        expect(eq(guest.blob(1, 1, 0, 8192), kDone) and eq(guest.blob(2, 1, 5, 8192), kDone));
        expect(eq(guest.command(0x208, 0, {1, 0, 0, 0}).type, 0x1106u) and eq(guest.command(0x208, 0, {2, 0, 8192, 0}).type, 0x1106u));
        world.signals = world.lends = false;
        guest.offer(0x207, 1, {0, 0}, 5, 2);
        guest.offer(0x10c, 1, {3, 2, 1, 0, 55, 0, 8192, 0});
        guest.offer(0x208, 0, {3, 0, 0, 0});
        expect(world.until([&] { return std::holds_alternative<gpu::Lend>(world.programs[round]->told.back()); }));
        guest.start(2);
        expect(world.until([&] { return world.placed.empty() && world.files == 0 && world.programs[round]->over; })) << round;
    }
    expect(world.until([&] { return render.unanswered() == 0; }));    // whoever answers does so after it has let go
    // The machine takes its addresses back: nothing is placed there after that.
    world.signals = world.lends = true;
    guest.command(0x200, 1, {0, 4});
    guest.blob(1, 1, 0, 8192);
    guest.command(0x208, 0, {1, 0, 0, 0});
    render.detach();
    expect(world.until([&] { return world.files == 0; }) and eq(world.placed.size(), 1u));
}};

UTest Render__AnyGuestIsOutlived{"Render.AnyGuestIsOutlived", tag{"virtio"}, clause{"HAL-VIRTIO-UNTRUSTED"}, [] {
    const char*     said   = std::getenv("OPENHAL_FUZZ_ROUNDS");
    const int       rounds = said ? std::atoi(said) : 400;
    std::mt19937_64 random{20261225};
    constexpr std::array<std::uint32_t, 14> kTypes{0x102, 0x108, 0x109, 0x10c, 0x10c, 0x200, 0x201, 0x202, 0x203, 0x207, 0x207, 0x208, 0x208, 0x209};
    for (int round = 0; round < rounds; ++round) {
        World          world;
        virtio::Render render(world.cards(), kAddresses);
        Driver         guest(world, render);
        const auto     few = [&](std::uint32_t most) { return static_cast<std::uint32_t>(random() % 8 ? random() % most : random()); };
        for (int i = 0; i < 40; ++i) {
            const auto type = kTypes[random() % kTypes.size()];
            const auto page = [&] { return static_cast<std::uint32_t>(random() % 20) * 4096; };
            std::array<std::uint32_t, 8> words{few(5), type == 0x10c ? 2 : type == 0x200 ? 4 : few(6), type == 0x208 ? page() : few(8), type == 0x10c ? 0 : few(8), few(3) * 333, 0, page(), 0};
            guest.offer(type, few(4), {words[0], words[1], words[2], words[3], words[4], words[5], words[6], words[7]}, random() % 3 ? 0 : random(), few(64));
            if (random() % 10 == 0) guest.start(2);
            if (random() % 20 == 0) guest.memory()[0x10000 + random() % 0x3000] = static_cast<std::byte>(random());
        }
        expect(guest.guards_untouched()) << round;
        render.detach();
    }
}};
