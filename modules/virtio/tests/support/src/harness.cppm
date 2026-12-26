// openhal.virtio.harness: a guest for the cases of openhal.virtio's devices -- its memory with guards around
// it, and the driver's side of one device's queues.
export module openhal.virtio.harness;

import std;
import openhal.conformance;
import openhal.machine;

export namespace openhal::virtio::harness {

inline constexpr std::size_t kMemory = 1u << 20, kGuard = 4096;
inline constexpr std::uint32_t kEntries = 8;

// A guest: its memory, with guards around it, and the driver's side of one device's queues.
struct Guest {
    std::vector<std::byte>     bytes;
    std::atomic<std::uint32_t> status{0};
    int                        raised{0};
    machine::Device&            device;
    std::array<std::uint16_t, 8> descriptor{}, offered{}, seen{};

    explicit Guest(machine::Device& d, std::size_t memory_size = kMemory)
        : bytes(kGuard + memory_size + kGuard, std::byte{0xa5}), device(d) {
        std::ranges::fill(memory(), std::byte{0});
        device.attach(machine::Memory(memory()), machine::Line{&status, [this] { ++raised; }});
    }
    std::span<std::byte> memory() { return std::span(bytes).subspan(kGuard, bytes.size() - 2 * kGuard); }
    bool guards_untouched() const {
        const auto kept = [](std::byte b) { return b == std::byte{0xa5}; };
        return std::all_of(bytes.begin(), bytes.begin() + kGuard, kept) && std::all_of(bytes.end() - kGuard, bytes.end(), kept);
    }
    void put(std::uint64_t at, std::uint64_t value, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i) memory()[at + i] = static_cast<std::byte>(value >> (8 * i));
    }
    std::uint64_t get(std::uint64_t at, std::size_t size) {
        std::uint64_t value = 0;
        for (std::size_t i = size; i > 0; --i) value = value << 8 | std::to_integer<std::uint64_t>(memory()[at + i - 1]);
        return value;
    }
    void write_register(std::uint64_t offset, std::uint32_t value) {
        std::array<std::byte, 4> four;
        for (std::size_t i = 0; i < 4; ++i) four[i] = static_cast<std::byte>(value >> (8 * i));
        device.write(offset, four);
    }
    std::uint32_t read_register(std::uint64_t offset) {
        std::array<std::byte, 4> four{};
        device.read(offset, four);
        std::uint32_t value = 0;
        for (std::size_t i = 4; i > 0; --i) value = value << 8 | std::to_integer<std::uint32_t>(four[i - 1]);
        return value;
    }
    static std::uint64_t base(std::uint32_t queue) { return 0x10000 + 0x4000 * queue; }
    void start(std::uint32_t queues, std::uint32_t size = kEntries) {
        write_register(0x70, 0);
        descriptor = offered = seen = {};
        for (std::uint32_t q = 0; q < queues; ++q) {
            std::ranges::fill(memory().subspan(base(q), 0x3000), std::byte{0});
            write_register(0x30, q);
            write_register(0x38, size);
            write_register(0x80, static_cast<std::uint32_t>(base(q)));
            write_register(0x90, static_cast<std::uint32_t>(base(q) + 0x1000));
            write_register(0xa0, static_cast<std::uint32_t>(base(q) + 0x2000));
            write_register(0x44, 1);
        }
        write_register(0x70, 0xf);    // acknowledged, a driver, features taken, ready
    }
    struct Buffer { std::uint64_t at; std::uint32_t length; bool write; };
    void add(std::uint32_t queue, std::initializer_list<Buffer> buffers) {
        const auto head = descriptor[queue] % kEntries;
        std::size_t left = buffers.size();
        for (const auto& b : buffers) {
            const auto at = base(queue) + 16 * (descriptor[queue]++ % kEntries);
            put(at, b.at, 8);
            put(at + 8, b.length, 4);
            put(at + 12, (b.write ? 2u : 0u) | (--left ? 1u : 0u), 2);
            put(at + 14, descriptor[queue] % kEntries, 2);
        }
        put(base(queue) + 0x1004 + 2 * (offered[queue] % kEntries), head, 2);
        put(base(queue) + 0x1002, ++offered[queue], 2);
    }
    void kick(std::uint32_t queue) { write_register(0x50, queue); }
    // The lengths of the requests the device has finished since the last look.
    std::vector<std::uint32_t> used(std::uint32_t queue) {
        std::vector<std::uint32_t> lengths;
        const auto to = static_cast<std::uint16_t>(get(base(queue) + 0x2002, 2));
        while (seen[queue] != to) lengths.push_back(static_cast<std::uint32_t>(get(base(queue) + 0x2008 + 8 * (seen[queue]++ % kEntries), 4)));
        return lengths;
    }
    void write_text(std::uint64_t at, std::string_view text) {
        std::memcpy(memory().data() + at, text.data(), text.size());
    }
    std::string text(std::uint64_t at, std::size_t length) {
        return std::string(reinterpret_cast<const char*>(memory().data()) + at, length);
    }
};

// Another processor of the guest: it writes over the memory at random, a few bytes at a time, where the queues
// and the requests of the cases lie, while a device reads there; until it goes.
class Scribbler {
public:
    Scribbler(std::span<std::byte> memory, std::uint64_t seed) : thread_([memory, seed](std::stop_token stop) {
        std::mt19937_64 random{seed};
        constexpr std::array<std::pair<std::size_t, std::size_t>, 3> kWhere{{{0x10000, 0x10000}, {0x80000, 0x2000}, {0x90000, 0x1000}}};
        while (!stop.stop_requested()) {
            const auto [from, length] = kWhere[random() % kWhere.size()];
            const std::uint64_t value = random() % 2 ? random() % 300 : random();
            const std::size_t at = from + random() % length;
            for (std::size_t i = 0; i < (std::size_t{1} << random() % 4) && at + i < memory.size(); ++i)
                std::atomic_ref<std::byte>(memory[at + i]).store(static_cast<std::byte>(value >> (8 * i)), std::memory_order_relaxed);
            std::this_thread::yield();
        }
    }) {}

private:
    std::jthread thread_;
};

inline std::span<const std::byte> bytes_of(std::string_view text) { return std::as_bytes(std::span(text)); }
inline auto into(std::string& out) {
    return [&out](std::span<const std::byte> b) { out.append(reinterpret_cast<const char*>(b.data()), b.size()); };
}

// What a conformance check found not held.
inline std::string told(const openhal::conformance::Report& report) {
    std::string all;
    for (const auto& f : report.failed) all += f + "; ";
    return all;
}

}  // namespace openhal::virtio::harness
