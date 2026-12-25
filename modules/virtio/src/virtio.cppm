// openhal.virtio: openhal's devices as a guest kernel drives them, virtio over mmio (virtio 1.2, the
// split queue). Everything the guest writes is untrusted: a queue is followed only as far as it lies
// wholly in the guest's memory, and one that cannot be followed stops the device until the guest resets
// it (openhal 0.6 §9.12).
export module openhal.virtio;

import std;
import openhal.machine;

export namespace openhal::virtio {

inline constexpr std::uint32_t kQueueSize = 256;    // the largest a queue is offered

// What one request of the guest holds: what the device reads, then where it writes.
struct Chain {
    std::uint16_t                         head { 0 };
    std::uint64_t                         setup { 0 };    // of the queue it was taken from
    std::vector<std::span<const std::byte>> readable;
    std::vector<std::span<std::byte>>     writable;
};

// The registers, the queues and the interrupt of one device. A kind of device derives from it and serves
// its queues.
class Mmio : public machine::Device {
public:
    machine::Description describe() const final;
    void window(machine::Window window) final;
    void attach(machine::Memory memory, machine::Line line) final;
    void read(std::uint64_t offset, std::span<std::byte> into) final;
    void write(std::uint64_t offset, std::span<const std::byte> from) final;
    void notify() final;
    void detach() final;

    // Whether a queue could not be followed since the guest last reset the device.
    bool broken() const { return (status_ & kNeedsReset) != 0; }

protected:
    Mmio(std::string name, std::uint32_t kind, std::uint32_t queues, std::uint64_t features);

    // The next request of a queue; nothing when there is none or the device is not being driven.
    std::optional<Chain> take(std::uint32_t queue);
    // How many requests the queue holds not yet taken, the device being driven.
    std::uint32_t offered(std::uint32_t queue) const;
    bool offers(std::uint32_t queue) const { return offered(queue) != 0; }
    // How many requests the queue can hold at all; nothing where it is not set up.
    std::uint32_t capacity(std::uint32_t queue) const { return queue < queues_.size() && queues_[queue].ready ? queues_[queue].size : 0; }
    // Whether the queue is still as it was set up when the request was taken from it. It is not after a
    // reset, a detach, or the guest taking the queue down: what is answered then is dropped.
    bool current(std::uint32_t queue, const Chain& chain) const { return queues_[queue].setup == chain.setup; }
    // The request is done, `written` bytes of its writable part filled.
    void finish(std::uint32_t queue, const Chain& chain, std::uint32_t written);
    // `length` bytes of the guest's memory at `address`, where they lie wholly in it. Under `guard_`.
    std::optional<std::span<std::byte>> guest(std::uint64_t address, std::uint64_t length) const { return memory_.at(address, length); }
    // The device places memory at so many bytes of addresses, which its driver knows by this number (a shared memory region,
    // virtio 1.2 §2.10). In the constructor.
    void shares(std::uint8_t region, std::uint64_t bytes) { region_ = region, shared_ = bytes; }
    // The device's configuration space, as its kind lays it out.
    std::vector<std::byte> config_;
    // The configuration space has changed: the guest is told. Under `guard_`.
    void reconfigured() { raise(2); }
    // Held by whoever touches the queues or the registers: the calls, and a completion that comes
    // from another context.
    mutable std::mutex guard_;
    // Serves every queue; under `guard_`.
    void serve_all();

    // A request's readable or writable part is one run of bytes, however the guest cut it up. `gather`
    // copies the readable part from `skip` on into `into`, `scatter` copies `from` into the writable part
    // from `skip` on; each says how many bytes it copied.
    static std::size_t length(std::span<const std::span<const std::byte>> parts);
    static std::size_t length(std::span<const std::span<std::byte>> parts);
    static std::size_t gather(const Chain& chain, std::size_t skip, std::span<std::byte> into);
    static std::size_t scatter(const Chain& chain, std::size_t skip, std::span<const std::byte> from);

private:
    static constexpr std::uint32_t kDriverOk = 4, kNeedsReset = 64;

    // What the guest sets up while it is not ready, and leaves as it is while it is.
    struct Queue {
        std::uint32_t size { 0 };
        bool          ready { false };
        std::uint64_t descriptors { 0 }, available { 0 }, used { 0 };
        std::uint16_t taken { 0 }, returned { 0 };
        std::uint64_t setup { 0 };
    };

    // Serves whatever `queue` holds; at most its size in requests, so that a guest that keeps adding
    // does not keep it forever (what it adds meanwhile is notified again).
    virtual void serve(std::uint32_t queue) = 0;
    virtual void reset() {}
    // The addresses it was given, and that they are not its own any more. Under `guard_`.
    virtual void placing(const machine::Window&) {}
    virtual void gone() {}
    // The guest wrote the configuration space, of which a kind of device keeps what it lets be written.
    // Under `guard_`.
    virtual void configure(std::uint64_t, std::span<const std::byte>) {}
    // Called after every call with `guard_` released, for what may not be done while it is held.
    virtual void after() {}

    std::expected<std::optional<Chain>, std::string_view> next(Queue& queue) const;
    void take_down();
    void reset_all();
    void fail();
    void raise(std::uint32_t bits);
    std::uint32_t register_read(std::uint64_t offset) const;
    void register_write(std::uint64_t offset, std::uint32_t value);

    std::string        name_;
    std::uint32_t      kind_;
    std::uint64_t      features_;
    machine::Memory     memory_;
    machine::Line       line_;
    std::vector<Queue> queues_;
    std::uint32_t      status_ { 0 }, selected_queue_ { 0 }, feature_word_ { 0 }, selected_region_ { 0 };
    std::uint32_t      region_ { 0 };                    // which the shared memory region is
    std::uint64_t      shared_ { 0 }, shared_at_ { 0 };  // its bytes and its address; 0 for none
    std::uint64_t      setups_ { 0 };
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

// A device whose requests are another's to answer (openhal 0.6 §9.14): each is copied out of the guest's
// memory, submitted with no lock held, and finished when that is told, from any context. The one that
// answers never touches the guest's memory, and what is answered after a reset, a detach, or the guest
// taking the queue down is dropped. The requests not yet answered are bounded: a guest that offers more
// waits.
class Submitting : public Mmio {
public:
    ~Submitting() override;

    std::size_t unanswered() const;

protected:
    // One request as the device keeps it until it is answered: its own memory, and what asks for the
    // answer. It holds no device, since a submission may outlive one.
    class Request {
    public:
        virtual ~Request() = default;
        virtual std::size_t bytes() const = 0;    // what it keeps
        // Asks for the answer, with no lock held; `done` is called once, from any context.
        virtual void submit(std::function<void(std::size_t result)> done) = 0;
        // Writes the answer into the guest's buffers, and says how many bytes; the device is there.
        virtual std::uint32_t deliver(const Chain& chain, std::size_t result) = 0;

    private:
        friend class Submitting;
        std::uint32_t queue_ { 0 };
        Chain         chain_;
        // Who is submitting it, while it is; an answer that comes from within leaves here what is next.
        std::atomic<std::thread::id>          submitter_ {};
        std::vector<std::shared_ptr<Request>> next_;
    };

    Submitting(std::string name, std::uint32_t kind, std::uint32_t queues, std::uint64_t features);

    // The request of `chain`, taken from `queue`; nothing where it was answered at once, with `finish`.
    virtual std::shared_ptr<Request> prepare(std::uint32_t queue, const Chain& chain) = 0;

    // No completion reaches the device from here on. A kind of device calls it in its destructor, before
    // what `prepare` uses goes.
    void abandon();

private:
    struct Alive;    // what a completion finds the device by, while it is there
    void serve(std::uint32_t queue) final;
    void after() final;
    bool room() const { return unanswered_ < 2 * kQueueSize && held_ < kHeldAtMost; }
    // Finishes one request; what waited for its room is taken and returned.
    std::vector<std::shared_ptr<Request>> answered(Request& request, std::size_t result);
    static void dispatch(const std::shared_ptr<Alive>& alive, std::vector<std::shared_ptr<Request>> requests);

    std::shared_ptr<Alive>                alive_;
    std::vector<std::shared_ptr<Request>> taken_;    // and not yet submitted
    std::size_t                           unanswered_ { 0 }, held_ { 0 };    // requests, and their bytes
    bool                                  full_ { false };                   // requests wait for room
    static constexpr std::size_t          kHeldAtMost = 32u << 20;
};

// A directory shared as virtio-fs: every request is a file service's to answer (openhal 0.6 §9.14).
class Share final : public Submitting {
public:
    // `tag` is what the guest mounts it by, at most 36 bytes.
    Share(std::string_view tag, machine::Submit submit);
    // A service that answers where it is asked.
    template <machine::FileService S>
    Share(std::string_view tag, S& service)
        : Share(tag, machine::Submit([&service](std::span<const machine::Bytes> q, std::span<const machine::MutableBytes> r,
                                               machine::Done done) { done(service.answer(q, r)); })) {}
    ~Share() override { abandon(); }

private:
    class Fuse;
    std::shared_ptr<Request> prepare(std::uint32_t queue, const Chain& chain) override;
    machine::Submit submit_;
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

machine::Description Mmio::describe() const {
    return {.name = name_, .hardware_id = "LNRO0005", .window = 0x1000, .notify = 0x50, .interrupt_status = 0x60, .interrupt_ack = 0x64,
            .shared = shared_};
}

void Mmio::window(machine::Window window) {
    const std::scoped_lock held{guard_};
    if (!shared_ || window.bytes < shared_) return;
    shared_at_ = window.address;
    placing(window);
}

void Mmio::attach(machine::Memory memory, machine::Line line) {
    const std::scoped_lock held{guard_};
    memory_ = memory;
    line_ = std::move(line);
}

void Mmio::take_down() {
    for (auto& queue : queues_) queue = {.setup = ++setups_};
}

void Mmio::detach() {
    const std::scoped_lock held{guard_};
    take_down();
    memory_ = {};
    line_ = {};
    status_ = 0;
    shared_at_ = 0;
    gone();
}

std::uint32_t Mmio::register_read(std::uint64_t offset) const {
    const Queue* queue = selected_queue_ < queues_.size() ? &queues_[selected_queue_] : nullptr;
    // A region that is not there has a length of all ones.
    const bool there = shared_at_ && selected_region_ == region_;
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
        case 0x0b0: return static_cast<std::uint32_t>(there ? shared_ : ~0ull);
        case 0x0b4: return static_cast<std::uint32_t>((there ? shared_ : ~0ull) >> 32);
        case 0x0b8: return static_cast<std::uint32_t>(there ? shared_at_ : ~0ull);
        case 0x0bc: return static_cast<std::uint32_t>((there ? shared_at_ : ~0ull) >> 32);
        default:    return 0;
    }
}

void Mmio::register_write(std::uint64_t offset, std::uint32_t value) {
    Queue* queue = selected_queue_ < queues_.size() ? &queues_[selected_queue_] : nullptr;
    const auto half = [&](std::uint64_t Queue::* address, bool high) {
        if (!queue || queue->ready) return;
        auto& a = queue->*address;
        a = high ? (a & 0xffffffffull) | std::uint64_t{value} << 32 : (a & ~0xffffffffull) | value;
    };
    switch (offset) {
        case 0x014: feature_word_ = value; break;
        case 0x030: selected_queue_ = value; break;
        case 0x038: if (queue && !queue->ready) queue->size = value; break;
        case 0x044:
            if (!queue) break;
            queue->ready = value & 1;
            queue->taken = queue->returned = 0;
            queue->setup = ++setups_;
            break;
        case 0x050: serve_all(); break;
        case 0x064: if (line_.status) line_.status->fetch_and(~value); break;
        case 0x070:
            if (value == 0) reset_all();
            else status_ = value | (status_ & kNeedsReset);
            break;
        case 0x080: case 0x084: half(&Queue::descriptors, offset == 0x084); break;
        case 0x090: case 0x094: half(&Queue::available, offset == 0x094); break;
        case 0x0a0: case 0x0a4: half(&Queue::used, offset == 0x0a4); break;
        case 0x0ac: selected_region_ = value; break;
        default: break;
    }
}

void Mmio::read(std::uint64_t offset, std::span<std::byte> into) {
    const std::scoped_lock held{guard_};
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
    if (offset >= 0x100) {
        const std::scoped_lock held{guard_};
        configure(offset - 0x100, from);
        return;
    }
    if (offset % 4 != 0 || from.size() != 4) return;
    {
        const std::scoped_lock held{guard_};
        register_write(offset, static_cast<std::uint32_t>(number(from)));
    }
    after();
}

void Mmio::notify() {
    {
        const std::scoped_lock held{guard_};
        serve_all();
    }
    after();
}

void Mmio::serve_all() {
    for (std::uint32_t i = 0; i < queues_.size(); ++i) serve(i);
}

void Mmio::reset_all() {
    take_down();
    status_ = selected_queue_ = feature_word_ = selected_region_ = 0;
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
    chain.setup = queue.setup;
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

std::uint32_t Mmio::offered(std::uint32_t index) const {
    if (index >= queues_.size() || !(status_ & kDriverOk) || broken() || !queues_[index].ready) return 0;
    const auto& queue = queues_[index];
    const auto available = memory_.at(queue.available, 4);
    if (!available || queue.available % 2 != 0) return 0;
    const std::uint16_t added = shared_word(available->subspan(2, 2)).load(std::memory_order_acquire) - queue.taken;
    return std::min<std::uint32_t>(added, queue.size);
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
    if (!current(index, chain)) return;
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
    const std::scoped_lock held{guard_};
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
    const std::scoped_lock held{guard_};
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
    if (message.size() < 8) return;
    const auto port = number(message.first(4));
    const auto event = static_cast<std::uint16_t>(number(message.subspan(4, 2)));
    const auto value = static_cast<std::uint16_t>(number(message.subspan(6, 2)));
    // What is said of the device itself names no port: a Linux says 0xffffffff there.
    if (event == kDeviceReady) {
        if (value) tell(kPortAdd, 1);
        return;
    }
    if (port != 0) return;    // there is one
    if (event == kPortReady && value) {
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

// ── a request's bytes ───────────────────────────────────────────────

std::size_t Mmio::length(std::span<const std::span<const std::byte>> parts) {
    std::size_t all = 0;
    for (const auto part : parts) all += part.size();
    return all;
}

std::size_t Mmio::length(std::span<const std::span<std::byte>> parts) {
    std::size_t all = 0;
    for (const auto part : parts) all += part.size();
    return all;
}

std::size_t Mmio::gather(const Chain& chain, std::size_t skip, std::span<std::byte> into) {
    std::size_t done = 0;
    for (const auto part : chain.readable) {
        const auto passed = std::min(skip, part.size());
        skip -= passed;
        const auto n = std::min(part.size() - passed, into.size() - done);
        std::ranges::copy(part.subspan(passed, n), into.begin() + static_cast<std::ptrdiff_t>(done));
        done += n;
    }
    return done;
}

std::size_t Mmio::scatter(const Chain& chain, std::size_t skip, std::span<const std::byte> from) {
    std::size_t done = 0;
    for (const auto part : chain.writable) {
        const auto passed = std::min(skip, part.size());
        skip -= passed;
        const auto n = std::min(part.size() - passed, from.size() - done);
        std::ranges::copy(from.subspan(done, n), part.begin() + static_cast<std::ptrdiff_t>(passed));
        done += n;
    }
    return done;
}

// ── requests another answers ────────────────────────────────────────

struct Submitting::Alive {
    std::mutex  lock;
    Submitting* device { nullptr };
};

Submitting::Submitting(std::string name, std::uint32_t kind, std::uint32_t queues, std::uint64_t features)
    : Mmio(std::move(name), kind, queues, features), alive_(std::make_shared<Alive>()) {
    alive_->device = this;
}

Submitting::~Submitting() { abandon(); }

void Submitting::abandon() {
    const std::scoped_lock held{alive_->lock};
    alive_->device = nullptr;
}

std::size_t Submitting::unanswered() const {
    const std::scoped_lock held{guard_};
    return unanswered_;
}

void Submitting::serve(std::uint32_t queue) {
    for (std::uint32_t served = 0;; ++served) {
        if (!room()) { full_ = true; return; }
        auto chain = take(queue);
        if (!chain) return;
        if (auto request = prepare(queue, *chain)) {
            request->queue_ = queue;
            request->chain_ = std::move(*chain);
            ++unanswered_;
            held_ += request->bytes();
            taken_.push_back(std::move(request));
        }
        if (served >= 2 * kQueueSize) return;    // what was added meanwhile is notified again
    }
}

void Submitting::after() {
    std::vector<std::shared_ptr<Request>> taken;
    {
        const std::scoped_lock held{guard_};
        taken.swap(taken_);
    }
    dispatch(alive_, std::move(taken));
}

// Holds no lock while it submits: a service may answer where it is asked. What such an answer made room
// for is submitted after it and not within it, so that a guest cannot make the answers nest.
void Submitting::dispatch(const std::shared_ptr<Alive>& alive, std::vector<std::shared_ptr<Request>> requests) {
    while (!requests.empty()) {
        std::vector<std::shared_ptr<Request>> more;
        for (auto& request : requests) {
            request->submitter_ = std::this_thread::get_id();
            request->submit([alive, request](std::size_t result) {
                std::vector<std::shared_ptr<Request>> next;
                {
                    const std::scoped_lock held{alive->lock};
                    if (alive->device) next = alive->device->answered(*request, result);
                }
                if (request->submitter_.load() == std::this_thread::get_id()) request->next_ = std::move(next);
                else dispatch(alive, std::move(next));
            });
            request->submitter_ = std::thread::id{};
            more.append_range(std::exchange(request->next_, {}));
        }
        requests = std::move(more);
    }
}

std::vector<std::shared_ptr<Submitting::Request>> Submitting::answered(Request& request, std::size_t result) {
    const std::scoped_lock held{guard_};
    --unanswered_;
    held_ -= request.bytes();
    if (current(request.queue_, request.chain_)) finish(request.queue_, request.chain_, request.deliver(request.chain_, result));
    if (std::exchange(full_, false)) serve_all();
    return std::exchange(taken_, {});
}

// ── share ───────────────────────────────────────────────────────────

namespace {
// The most of one request or reply that is carried: FUSE's largest and its header.
constexpr std::size_t kLargest = (1u << 20) + 4096;
}

// A FUSE request: what the guest asks, and room for the reply as large as the guest's.
class Share::Fuse final : public Share::Request {
public:
    Fuse(machine::Submit submit, std::size_t asked, std::size_t room) : submit_(std::move(submit)), asked(asked), reply(room) {}
    std::size_t bytes() const override { return asked.size() + reply.size(); }
    void submit(std::function<void(std::size_t)> done) override {
        asked_part_ = asked;
        reply_part_ = reply;
        submit_({&asked_part_, 1}, {&reply_part_, 1}, std::move(done));
    }
    std::uint32_t deliver(const Chain& chain, std::size_t length) override {
        return static_cast<std::uint32_t>(scatter(chain, 0, std::span(reply).first(std::min(length, reply.size()))));
    }

private:
    machine::Submit      submit_;
    machine::Bytes       asked_part_;    // the one piece each, as the service is given them
    machine::MutableBytes reply_part_;

public:
    std::vector<std::byte> asked, reply;
};

Share::Share(std::string_view tag, machine::Submit submit) : Submitting("share", 26, 2, 0), submit_(std::move(submit)) {
    config_.resize(40);
    for (std::size_t i = 0; i < std::min<std::size_t>(tag.size(), 36); ++i) config_[i] = static_cast<std::byte>(tag[i]);
    config_[36] = std::byte{1};    // one queue of requests, beside the one for urgent ones
}

std::shared_ptr<Share::Request> Share::prepare(std::uint32_t, const Chain& chain) {
    auto request = std::make_shared<Fuse>(submit_, std::min(length(chain.readable), kLargest), std::min(length(chain.writable), kLargest));
    gather(chain, 0, request->asked);
    return request;
}

}  // namespace openhal::virtio
