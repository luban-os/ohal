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
    std::uint64_t                         setup { 0 };    // of the queue it was taken from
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
    void detach() final;

    // Whether a queue could not be followed since the guest last reset the device.
    bool broken() const { return (status_ & kNeedsReset) != 0; }

protected:
    Mmio(std::string name, std::uint32_t kind, std::uint32_t queues, std::uint64_t features);

    // The next request of a queue; nothing when there is none or the device is not being driven.
    std::optional<Chain> take(std::uint32_t queue);
    // Whether the queue is still as it was set up when the request was taken from it. It is not after a
    // reset, a detach, or the guest taking the queue down: what is answered then is dropped.
    bool current(std::uint32_t queue, const Chain& chain) const { return queues_[queue].setup == chain.setup; }
    // The request is done, `written` bytes of its writable part filled.
    void finish(std::uint32_t queue, const Chain& chain, std::uint32_t written);
    // The device's configuration space, as its kind lays it out.
    std::vector<std::byte> config_;
    // Held by whoever touches the queues or the registers: the calls, and a completion that comes
    // from another context.
    mutable std::mutex guard_;
    // Serves every queue; under `guard_`.
    void serve_all();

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
    device::Memory     memory_;
    device::Line       line_;
    std::vector<Queue> queues_;
    std::uint32_t      status_ { 0 }, selected_queue_ { 0 }, feature_word_ { 0 };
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

// A directory shared as virtio-fs: every request is a file service's to answer (openhal 0.6 §9.14).
// A request is copied out of the guest's memory and submitted with room for the reply; the reply is
// copied in when it is told of, from any context. The service never touches the guest's memory, and
// what is answered after a reset or a detach is dropped.
class Share final : public Mmio {
public:
    // `tag` is what the guest mounts it by, at most 36 bytes.
    Share(std::string_view tag, device::Submit submit);
    // A service that answers where it is asked.
    template <device::FileService S>
    Share(std::string_view tag, S& service)
        : Share(tag, device::Submit([&service](std::span<const device::Bytes> q, std::span<const device::MutableBytes> r,
                                               device::Done done) { done(service.answer(q, r)); })) {}
    ~Share() override;

    std::size_t unanswered() const;

private:
    struct Request;
    struct Alive;    // what a completion finds the device by, while it is there
    void serve(std::uint32_t queue) override;
    void after() override;
    bool room() const { return unanswered_ < 2 * kQueueSize && held_ < kHeldAtMost; }
    // Finishes one request; what waited for its room is taken and returned.
    std::vector<std::shared_ptr<Request>> answered(Request& request, std::size_t length);
    static void dispatch(const std::shared_ptr<Alive>& alive, const device::Submit& submit,
                         std::vector<std::shared_ptr<Request>> requests);
    device::Submit                        submit_;
    std::shared_ptr<Alive>                alive_;
    std::vector<std::shared_ptr<Request>> taken_;    // and not yet submitted
    std::size_t                           unanswered_ { 0 }, held_ { 0 };    // requests, and their bytes
    bool                                  full_ { false };                   // requests wait for room
    // The most bytes of requests not yet answered: a guest that offers more waits.
    static constexpr std::size_t          kHeldAtMost = 32u << 20;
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
    if (offset >= 0x100 || offset % 4 != 0 || from.size() != 4) return;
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

// ── share ───────────────────────────────────────────────────────────

namespace {
// The most of one request or reply that is carried: FUSE's largest and its header.
constexpr std::size_t kLargest = (1u << 20) + 4096;
}

struct Share::Request {
    std::uint32_t          queue { 0 };
    Chain                  chain;
    std::vector<std::byte> asked, reply;
    device::Bytes          asked_part;    // the one piece each, as the service is given them
    device::MutableBytes   reply_part;
    // Who is submitting it, while it is; an answer that comes from within leaves here what is next.
    std::atomic<std::thread::id>          submitter {};
    std::vector<std::shared_ptr<Request>> next;
};

struct Share::Alive {
    std::mutex lock;
    Share*     share { nullptr };
};

Share::Share(std::string_view tag, device::Submit submit)
    : Mmio("share", 26, 2, 0), submit_(std::move(submit)), alive_(std::make_shared<Alive>()) {
    alive_->share = this;
    config_.resize(40);
    for (std::size_t i = 0; i < std::min<std::size_t>(tag.size(), 36); ++i) config_[i] = static_cast<std::byte>(tag[i]);
    config_[36] = std::byte{1};    // one queue of requests, beside the one for urgent ones
}

Share::~Share() {
    const std::scoped_lock held{alive_->lock};
    alive_->share = nullptr;
}

std::size_t Share::unanswered() const {
    const std::scoped_lock held{guard_};
    return unanswered_;
}

void Share::serve(std::uint32_t queue) {
    for (;;) {
        if (!room()) { full_ = true; return; }
        auto chain = take(queue);
        if (!chain) return;
        auto request = std::make_shared<Request>();
        std::size_t room = 0;
        for (const auto part : chain->writable) room += part.size();
        for (const auto part : chain->readable)
            request->asked.append_range(part.first(std::min(part.size(), kLargest - request->asked.size())));
        request->reply.resize(std::min(room, kLargest));
        request->queue = queue;
        request->chain = std::move(*chain);
        request->asked_part = request->asked;
        request->reply_part = request->reply;
        ++unanswered_;
        held_ += request->asked.size() + request->reply.size();
        taken_.push_back(std::move(request));
    }
}

void Share::after() {
    std::vector<std::shared_ptr<Request>> taken;
    {
        const std::scoped_lock held{guard_};
        taken.swap(taken_);
    }
    dispatch(alive_, submit_, std::move(taken));
}

// Holds no lock while it submits: a service may answer where it is asked. What such an answer made room
// for is submitted after it and not within it, so that a guest cannot make the answers nest.
void Share::dispatch(const std::shared_ptr<Alive>& alive, const device::Submit& submit,
                     std::vector<std::shared_ptr<Request>> requests) {
    while (!requests.empty()) {
        std::vector<std::shared_ptr<Request>> more;
        for (auto& request : requests) {
            request->submitter = std::this_thread::get_id();
            submit({&request->asked_part, 1}, {&request->reply_part, 1}, [alive, submit, request](std::size_t length) {
                std::vector<std::shared_ptr<Request>> next;
                {
                    const std::scoped_lock held{alive->lock};
                    if (alive->share) next = alive->share->answered(*request, length);
                }
                if (request->submitter.load() == std::this_thread::get_id()) request->next = std::move(next);
                else dispatch(alive, submit, std::move(next));
            });
            request->submitter = std::thread::id{};
            more.append_range(std::exchange(request->next, {}));
        }
        requests = std::move(more);
    }
}

std::vector<std::shared_ptr<Share::Request>> Share::answered(Request& request, std::size_t length) {
    const std::scoped_lock held{guard_};
    --unanswered_;
    held_ -= request.asked.size() + request.reply.size();
    if (current(request.queue, request.chain)) {
        std::size_t done = 0;
        const auto filled = std::min(length, request.reply.size());
        for (const auto part : request.chain.writable) {
            const auto n = std::min(part.size(), filled - done);
            std::ranges::copy(std::span(request.reply).subspan(done, n), part.begin());
            done += n;
        }
        finish(request.queue, request.chain, static_cast<std::uint32_t>(done));
    }
    if (std::exchange(full_, false)) serve_all();
    return std::exchange(taken_, {});
}

}  // namespace openhal::virtio
