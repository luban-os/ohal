// openhal.virtio: openhal's devices as a guest kernel drives them, virtio over mmio (virtio 1.2, the
// split queue). Everything the guest writes is untrusted: a queue is followed only as far as it lies
// wholly in the guest's memory, and one that cannot be followed stops the device until the guest resets
// it (openhal 0.6 §9.12).
export module openhal.virtio;

import std;
import openhal.device;

export namespace openhal::virtio {

inline constexpr std::uint32_t kQueueSize = 256;    // the largest a queue is offered

// What one request of the guest holds: what the device reads, then where it writes.
struct Chain {
    std::uint16_t                         head { 0 };
    std::vector<std::span<const std::byte>> readable;
    std::vector<std::span<std::byte>>     writable;
};

// The registers, the queues and the interrupt of one device. A kind of device derives from it and serves
// its queues.
class Mmio : public device::Device {
public:
    device::Description describe() const final;
    void attach(device::Memory memory, device::Line line) final;
    void read(std::uint64_t offset, std::span<std::byte> into) final;
    void write(std::uint64_t offset, std::span<const std::byte> from) final;
    void notify() final;

    // Whether a queue could not be followed since the guest last reset the device.
    bool broken() const { return (status_ & kNeedsReset) != 0; }

protected:
    Mmio(std::string name, std::uint32_t kind, std::uint32_t queues, std::uint64_t features);

    // The next request of a queue; nothing when there is none or the device is not being driven.
    std::optional<Chain> take(std::uint32_t queue);
    // The request is done, `written` bytes of its writable part filled.
    void finish(std::uint32_t queue, const Chain& chain, std::uint32_t written);
    // The device's configuration space, as its kind lays it out.
    std::vector<std::byte> config_;

private:
    static constexpr std::uint32_t kDriverOk = 4, kNeedsReset = 64;

    struct Queue {
        std::uint32_t size { 0 };
        bool          ready { false };
        std::uint64_t descriptors { 0 }, available { 0 }, used { 0 };
        std::uint16_t taken { 0 }, returned { 0 };
    };

    // Serves whatever `queue` holds; at most its size in requests, so that a guest that keeps adding
    // does not keep it forever (what it adds meanwhile is notified again).
    virtual void serve(std::uint32_t queue) = 0;
    virtual void reset() {}

    std::expected<std::optional<Chain>, std::string_view> next(Queue& queue) const;
    void reset_all();
    void fail();
    void raise(std::uint32_t bits);
    std::uint32_t register_read(std::uint64_t offset) const;
    void register_write(std::uint64_t offset, std::uint32_t value);

    std::string        name_;
    std::uint32_t      kind_;
    std::uint64_t      features_;
    device::Memory     memory_;
    device::Line       line_;
    std::vector<Queue> queues_;
    std::uint32_t      status_ { 0 }, selected_queue_ { 0 }, feature_word_ { 0 };
};

// Takes what the guest writes to its console and gives it what is typed.
class Console final : public Mmio {
public:
    using Output = std::function<void(std::span<const std::byte>)>;
    explicit Console(Output output);
    // Bytes for the guest, held until it has room; how many are taken (the rest are to be offered again).
    std::size_t input(std::span<const std::byte> bytes);

private:
    void serve(std::uint32_t queue) override;
    Output                output_;
    std::deque<std::byte> pending_;
};

// Fills the guest's buffers with random bytes.
class Random final : public Mmio {
public:
    using Fill = std::function<void(std::span<std::byte>)>;
    explicit Random(Fill fill);

private:
    void serve(std::uint32_t queue) override;
    Fill fill_;
};

// A byte stream between the guest and whoever runs it: a virtio console with one named port, which the
// guest reads and writes as it is (`/dev/virtio-ports/<name>`).
class Control final : public Mmio {
public:
    Control(std::string port, Console::Output output);
    std::size_t input(std::span<const std::byte> bytes);
    bool open() const { return open_; }    // the guest holds the port open

private:
    void serve(std::uint32_t queue) override;
    void reset() override;
    void hear(std::span<const std::byte> message);
    void tell(std::uint16_t event, std::uint16_t value, std::string_view name = {});
    void flush();
    std::string                        port_;
    Console::Output                    output_;
    std::deque<std::byte>              pending_;
    std::deque<std::vector<std::byte>> messages_;    // for the guest's control queue
    bool                               open_ { false };
};

// A directory shared as virtio-fs: every request is a file service's to answer (openhal 0.6 §9.14).
class Share final : public Mmio {
public:
    using Answer = std::function<std::size_t(std::span<const device::Bytes>, std::span<const device::MutableBytes>)>;
    // `tag` is what the guest mounts it by, at most 36 bytes.
    Share(std::string_view tag, Answer answer);
    template <device::FileService S>
    Share(std::string_view tag, S& service)
        : Share(tag, Answer([&service](std::span<const device::Bytes> q, std::span<const device::MutableBytes> r) {
              return service.answer(q, r);
          })) {}

private:
    void serve(std::uint32_t queue) override;
    Answer answer_;
};

}  // namespace openhal::virtio

module :private;

namespace openhal::virtio {

namespace {

// Numbers of the guest's memory and of registers: little-endian, read once.
std::uint64_t number(std::span<const std::byte> bytes) {
    std::uint64_t value = 0;
    for (std::size_t i = std::min<std::size_t>(bytes.size(), 8); i > 0; --i) value = value << 8 | std::to_integer<std::uint64_t>(bytes[i - 1]);
    return value;
}

void put(std::span<std::byte> into, std::uint64_t value) {
    for (std::size_t i = 0; i < into.size(); ++i) into[i] = static_cast<std::byte>(i < 8 ? value >> (8 * i) : 0);
}

// A word of the guest's memory that the guest reads or writes while the device does.
std::atomic_ref<std::uint16_t> shared_word(std::span<std::byte> two) {
    return std::atomic_ref<std::uint16_t>(*reinterpret_cast<std::uint16_t*>(two.data()));
}

std::uint32_t copy_out(std::span<const std::span<std::byte>> into, std::deque<std::byte>& from) {
    std::uint32_t copied = 0;
    for (const auto part : into) {
        const auto n = std::min(part.size(), from.size());
        std::copy_n(from.begin(), n, part.begin());
        from.erase(from.begin(), from.begin() + static_cast<std::ptrdiff_t>(n));
        copied += static_cast<std::uint32_t>(n);
    }
    return copied;
}

constexpr std::size_t kHeld = 1u << 16;    // the bytes for a guest held at most

std::size_t hold(std::deque<std::byte>& pending, std::span<const std::byte> bytes) {
    const auto n = std::min(bytes.size(), kHeld - std::min(kHeld, pending.size()));
    pending.insert(pending.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(n));
    return n;
}

constexpr std::uint64_t kVersion1 = 1ull << 32, kMultiport = 1ull << 1;

}  // namespace

// ── registers ───────────────────────────────────────────────────────

Mmio::Mmio(std::string name, std::uint32_t kind, std::uint32_t queues, std::uint64_t features)
    : name_(std::move(name)), kind_(kind), features_(features | kVersion1), queues_(queues) {}

device::Description Mmio::describe() const {
    return {.name = name_, .hardware_id = "LNRO0005", .window = 0x1000, .notify = 0x50, .interrupt_status = 0x60, .interrupt_ack = 0x64};
}

void Mmio::attach(device::Memory memory, device::Line line) {
    memory_ = memory;
    line_ = std::move(line);
}

std::uint32_t Mmio::register_read(std::uint64_t offset) const {
    const Queue* queue = selected_queue_ < queues_.size() ? &queues_[selected_queue_] : nullptr;
    switch (offset) {
        case 0x000: return 0x74726976;    // "virt"
        case 0x004: return 2;
        case 0x008: return kind_;
        case 0x00c: return 0x4c41484f;    // "OHAL"
        case 0x010: return feature_word_ < 2 ? static_cast<std::uint32_t>(features_ >> (32 * feature_word_)) : 0;
        case 0x034: return queue ? kQueueSize : 0;
        case 0x044: return queue && queue->ready;
        case 0x060: return line_.status ? line_.status->load() : 0;
        case 0x070: return status_;
        case 0x0b0:
        case 0x0b4: return ~0u;           // no shared memory region
        default:    return 0;
    }
}

void Mmio::register_write(std::uint64_t offset, std::uint32_t value) {
    Queue* queue = selected_queue_ < queues_.size() ? &queues_[selected_queue_] : nullptr;
    const auto half = [value](std::uint64_t& address, bool high) {
        address = high ? (address & 0xffffffffull) | std::uint64_t{value} << 32 : (address & ~0xffffffffull) | value;
    };
    switch (offset) {
        case 0x014: feature_word_ = value; break;
        case 0x030: selected_queue_ = value; break;
        case 0x038: if (queue && !queue->ready) queue->size = value; break;
        case 0x044:
            if (!queue) break;
            queue->ready = value & 1;
            queue->taken = queue->returned = 0;
            break;
        case 0x050: notify(); break;
        case 0x064: if (line_.status) line_.status->fetch_and(~value); break;
        case 0x070:
            if (value == 0) reset_all();
            else status_ = value | (status_ & kNeedsReset);
            break;
        case 0x080: case 0x084: if (queue) half(queue->descriptors, offset == 0x084); break;
        case 0x090: case 0x094: if (queue) half(queue->available, offset == 0x094); break;
        case 0x0a0: case 0x0a4: if (queue) half(queue->used, offset == 0x0a4); break;
        default: break;
    }
}

void Mmio::read(std::uint64_t offset, std::span<std::byte> into) {
    if (offset >= 0x100) {
        for (std::size_t i = 0; i < into.size(); ++i) {
            const auto at = offset - 0x100 + i;
            into[i] = at < config_.size() ? config_[static_cast<std::size_t>(at)] : std::byte{0};
        }
        return;
    }
    put(into, offset % 4 == 0 && into.size() == 4 ? register_read(offset) : 0);
}

void Mmio::write(std::uint64_t offset, std::span<const std::byte> from) {
    if (offset < 0x100 && offset % 4 == 0 && from.size() == 4) register_write(offset, static_cast<std::uint32_t>(number(from)));
}

void Mmio::notify() {
    for (std::uint32_t i = 0; i < queues_.size(); ++i) serve(i);
}

void Mmio::reset_all() {
    for (auto& queue : queues_) queue = {};
    status_ = selected_queue_ = feature_word_ = 0;
    if (line_.status) line_.status->store(0);
    reset();
}

void Mmio::raise(std::uint32_t bits) {
    if (line_.status) line_.status->fetch_or(bits);
    if (line_.raise) line_.raise();
}

void Mmio::fail() {
    status_ |= kNeedsReset;
    raise(2);    // the configuration changed: the status says why
}

// ── queues ──────────────────────────────────────────────────────────

std::expected<std::optional<Chain>, std::string_view> Mmio::next(Queue& queue) const {
    const auto size = queue.size;
    if (size == 0 || size > kQueueSize || !std::has_single_bit(size)) return std::unexpected("a queue's size");
    const auto descriptors = memory_.at(queue.descriptors, 16ull * size);
    const auto available = memory_.at(queue.available, 4ull + 2ull * size);
    const auto used = memory_.at(queue.used, 4ull + 8ull * size);
    if (!descriptors || !available || !used || queue.descriptors % 16 || queue.available % 2 || queue.used % 4)
        return std::unexpected("a queue outside the memory, or not aligned");
    const auto offered = shared_word(available->subspan(2, 2)).load(std::memory_order_acquire);
    const auto waiting = static_cast<std::uint16_t>(offered - queue.taken);
    if (waiting == 0) return std::nullopt;
    if (waiting > size) return std::unexpected("more requests than the queue holds");

    Chain chain;
    chain.head = static_cast<std::uint16_t>(number(available->subspan(4 + 2 * (queue.taken % size), 2)));
    ++queue.taken;
    std::uint64_t total = 0;
    std::uint32_t index = chain.head;
    // A chain longer than the queue visits a descriptor twice: it has no end.
    for (std::uint32_t seen = 0;; ++seen) {
        if (index >= size || seen >= size) return std::unexpected("a chain that leaves the queue or does not end");
        std::array<std::byte, 16> d;
        std::ranges::copy(descriptors->subspan(16 * index, 16), d.begin());
        const std::span<const std::byte> one{d};
        const auto length = number(one.subspan(8, 4));
        const auto flags = number(one.subspan(12, 2));
        const auto buffer = memory_.at(number(one.first(8)), length);
        total += length;
        if (!buffer || total > (1u << 30) || (flags & ~3u)) return std::unexpected("a buffer outside the memory");
        if (flags & 2) chain.writable.push_back(*buffer);
        else chain.readable.push_back(*buffer);
        if (!(flags & 1)) return chain;
        index = static_cast<std::uint32_t>(number(one.subspan(14, 2)));
    }
}

std::optional<Chain> Mmio::take(std::uint32_t index) {
    if (index >= queues_.size() || !(status_ & kDriverOk) || broken() || !queues_[index].ready) return std::nullopt;
    auto taken = next(queues_[index]);
    if (!taken) {
        fail();
        return std::nullopt;
    }
    return *std::move(taken);
}

void Mmio::finish(std::uint32_t index, const Chain& chain, std::uint32_t written) {
    auto& queue = queues_[index];
    const auto used = memory_.at(queue.used, 4ull + 8ull * queue.size);
    const auto available = memory_.at(queue.available, 4);
    if (!used || !available) return fail();
    const auto element = used->subspan(4 + 8 * (queue.returned % queue.size), 8);
    put(element.first(4), chain.head);
    put(element.last(4), written);
    shared_word(used->subspan(2, 2)).store(++queue.returned, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (!(number(available->first(2)) & 1)) raise(1);    // unless the guest is looking by itself
}

// ── console ─────────────────────────────────────────────────────────

Console::Console(Output output) : Mmio("console", 3, 2, 0), output_(std::move(output)) {}

std::size_t Console::input(std::span<const std::byte> bytes) {
    const auto n = hold(pending_, bytes);
    serve(0);
    return n;
}

void Console::serve(std::uint32_t queue) {
    for (std::uint32_t served = 0; served < kQueueSize; ++served) {
        if (queue == 0 && pending_.empty()) return;
        const auto chain = take(queue);
        if (!chain) return;
        if (queue == 0) {
            finish(queue, *chain, copy_out(chain->writable, pending_));
            continue;
        }
        for (const auto part : chain->readable) output_(part);
        finish(queue, *chain, 0);
    }
}

// ── random ──────────────────────────────────────────────────────────

Random::Random(Fill fill) : Mmio("random", 4, 1, 0), fill_(std::move(fill)) {}

void Random::serve(std::uint32_t queue) {
    for (std::uint32_t served = 0; served < kQueueSize; ++served) {
        const auto chain = take(queue);
        if (!chain) return;
        std::uint32_t written = 0;
        for (const auto part : chain->writable) {
            // Enough to seed a pool; a guest asks again for more.
            const auto some = part.first(std::min<std::size_t>(part.size(), 4096 - std::min<std::uint32_t>(written, 4096)));
            fill_(some);
            written += static_cast<std::uint32_t>(some.size());
        }
        finish(queue, *chain, written);
    }
}

// ── control ─────────────────────────────────────────────────────────

namespace {
// The console's control messages (virtio 1.2 §5.3.6).
constexpr std::uint16_t kDeviceReady = 0, kPortAdd = 1, kPortReady = 3, kPortOpen = 6, kPortName = 7;
constexpr std::uint32_t kReceive = 0, kTransmit = 1, kControlReceive = 2, kControlTransmit = 3;
}

Control::Control(std::string port, Console::Output output)
    : Mmio("control", 3, 4, kMultiport), port_(std::move(port)), output_(std::move(output)) {
    config_.resize(8);
    config_[4] = std::byte{1};    // one port
}

std::size_t Control::input(std::span<const std::byte> bytes) {
    const auto n = hold(pending_, bytes);
    serve(kReceive);
    return n;
}

void Control::reset() {
    open_ = false;
    messages_.clear();
}

void Control::tell(std::uint16_t event, std::uint16_t value, std::string_view name) {
    std::vector<std::byte> message(8);
    put(std::span(message).subspan(4, 2), event);
    put(std::span(message).subspan(6, 2), value);
    for (const char c : name) message.push_back(static_cast<std::byte>(c));
    if (messages_.size() < 16) messages_.push_back(std::move(message));    // a guest that asks and never listens
}

void Control::hear(std::span<const std::byte> message) {
    if (message.size() < 8 || number(message.first(4)) > 0xffff) return;
    const auto event = static_cast<std::uint16_t>(number(message.subspan(4, 2)));
    const auto value = static_cast<std::uint16_t>(number(message.subspan(6, 2)));
    if (event == kDeviceReady && value) tell(kPortAdd, 1);
    if (event == kPortReady && value && number(message.first(4)) == 0) {
        tell(kPortName, 1, port_);
        tell(kPortOpen, 1);
    }
    if (event == kPortOpen) open_ = value != 0;
}

void Control::flush() {
    for (std::uint32_t served = 0; served < kQueueSize && !messages_.empty(); ++served) {
        const auto chain = take(kControlReceive);
        if (!chain) return;
        std::deque<std::byte> message(messages_.front().begin(), messages_.front().end());
        messages_.pop_front();
        finish(kControlReceive, *chain, copy_out(chain->writable, message));
    }
}

void Control::serve(std::uint32_t queue) {
    if (queue == kControlReceive) return flush();
    for (std::uint32_t served = 0; served < kQueueSize; ++served) {
        if (queue == kReceive && (pending_.empty() || !open_)) return;
        const auto chain = take(queue);
        if (!chain) break;
        std::uint32_t written = 0;
        if (queue == kReceive) written = copy_out(chain->writable, pending_);
        if (queue == kTransmit)
            for (const auto part : chain->readable) output_(part);
        if (queue == kControlTransmit) {
            std::array<std::byte, 8> message{};
            std::size_t have = 0;
            for (const auto part : chain->readable) {
                const auto n = std::min(part.size(), message.size() - have);
                std::ranges::copy(part.first(n), message.begin() + static_cast<std::ptrdiff_t>(have));
                have += n;
            }
            hear(std::span(message).first(have));
        }
        finish(queue, *chain, written);
    }
    if (queue == kControlTransmit) {
        flush();
        serve(kReceive);    // the port may have been opened
    }
}

// ── share ───────────────────────────────────────────────────────────

Share::Share(std::string_view tag, Answer answer) : Mmio("share", 26, 2, 0), answer_(std::move(answer)) {
    config_.resize(40);
    for (std::size_t i = 0; i < std::min<std::size_t>(tag.size(), 36); ++i) config_[i] = static_cast<std::byte>(tag[i]);
    config_[36] = std::byte{1};    // one queue of requests, beside the one for urgent ones
}

void Share::serve(std::uint32_t queue) {
    for (std::uint32_t served = 0; served < kQueueSize; ++served) {
        const auto chain = take(queue);
        if (!chain) return;
        std::size_t room = 0;
        for (const auto part : chain->writable) room += part.size();
        const auto written = std::min(answer_(chain->readable, chain->writable), room);
        finish(queue, *chain, static_cast<std::uint32_t>(written));
    }
}

}  // namespace openhal::virtio
