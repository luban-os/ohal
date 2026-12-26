// openhal.gpu.ring: when a ring's reader sleeps, and what its writer may count on then.
import std;
import mcpplibs.mtest;
import openhal.gpu.memory;
import openhal.gpu.ring;

using namespace mcpplibs::mtest;
using namespace openhal::gpu;
using namespace std::chrono_literals;

namespace {

// A ring of 4 KiB whose commands are words nobody looks at, and its writer.
struct Written {
    static constexpr std::uint64_t kHead = 0, kTail = 64, kStatus = 128, kBuffer = 4096;
    std::shared_ptr<Shared> memory;
    std::shared_ptr<Ring>   ring;
    std::uint32_t           tail { 0 };

    explicit Written(std::chrono::nanoseconds idle) : memory(*Shared::make(std::max<std::uint64_t>(Shared::unit(), 8192))) {
        ring = std::make_shared<Ring>(1, Ring::Layout{.memory = memory, .head = kHead, .tail = kTail, .status = kStatus, .buffer = kBuffer, .size = 4096, .idle = idle});
        ring->start([](std::span<const std::byte> bytes, const std::function<void(std::size_t)>& came) { return came(bytes.size()), true; }, [](const auto&) {});
    }
    ~Written() { ring->stop(); }

    std::uint32_t word(std::uint64_t at) const { return std::atomic_ref(*reinterpret_cast<std::uint32_t*>(memory->bytes().data() + at)).load(); }
    void write() { std::atomic_ref(*reinterpret_cast<std::uint32_t*>(memory->bytes().data() + kTail)).store(tail += 4); }
    bool sleeps() const { return word(kStatus) & Ring::kIdle; }
};

bool within(std::chrono::milliseconds time, const std::function<bool()>& so) {
    const auto until = std::chrono::steady_clock::now() + time;
    while (!so()) {
        if (std::chrono::steady_clock::now() > until) return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

}  // namespace

// Mesa's writer wakes a ring once in the time the ring is to look for more, however often it writes: a reader that was woken
// and found nothing yet has to look for that time again.
UTest Ring__WhoWasWokenLooksForAWhile{"Ring.WhoWasWokenLooksForAWhile", tag{"gpu"}, clause{"HAL-GPU-RING"}, [] {
    Written at{1s};
    expect(fatal(within(5s, [&] { return at.sleeps(); })));
    at.ring->wake();
    expect(within(500ms, [&] { return !at.sleeps(); }));
    at.write();
    expect(within(5s, [&] { return at.word(Written::kHead) == at.tail; }));
}};

// What wakes a ring may stand behind the wait for it on the connection.
UTest Ring__WhoWaitsForItWakesIt{"Ring.WhoWaitsForItWakesIt", tag{"gpu"}, clause{"HAL-GPU-RING"}, [] {
    Written at{1ms};
    expect(fatal(within(5s, [&] { return at.sleeps(); })));
    at.write();
    const auto until = std::chrono::steady_clock::now() + 5s;
    expect(at.ring->wait_head(at.tail, [&] { return std::chrono::steady_clock::now() < until; }));
}};
