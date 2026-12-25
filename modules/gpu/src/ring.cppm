// openhal.gpu.ring: a ring of commands as its reader has it (openhal §11.5): a thread that takes what was written out of
// shared memory, has it carried out in order, and says how far it has come.
export module openhal.gpu.ring;

import std;
import openhal.gpu;
import openhal.gpu.memory;

export namespace openhal::gpu {

class Ring : public std::enable_shared_from_this<Ring> {
public:
    // Where its words and its bytes are, as its writer said.
    struct Layout {
        std::shared_ptr<Shared>  memory;
        std::uint64_t            head { 0 }, tail { 0 }, status { 0 }, buffer { 0 }, size { 0 }, extra { 0 }, extra_size { 0 };
        std::chrono::nanoseconds idle {};    // how long the reader looks for more before it sleeps
        std::chrono::microseconds report {}; // how often it says that it is there, where its writer asks for that
    };
    // Bits of the status word.
    static constexpr std::uint32_t kIdle = 1, kFatal = 2, kAlive = 4;

    // Carries out the whole commands `bytes` holds, one after another: calls `came` with how many bytes more they took. False
    // when there is nothing to go on with.
    using Run = std::function<bool(std::span<const std::byte> bytes, const std::function<void(std::size_t)>& came)>;

    // An empty reason when the layout is one.
    static std::string wrong(const Layout& layout);
    explicit Ring(std::uint64_t number, Layout layout) : number_(number), at_(std::move(layout)), head_(*word(at_.head)) {}

    // Its thread, which ends with `stop`, or when `run` says so. `said` tells the ring's writer something.
    void start(Run run, std::function<void(const Message&)> said);
    void stop();
    void wake();                              // there may be more to read
    void tell(std::uint32_t position);        // says when the head has come there
    void message(std::uint64_t number);       // so many of the connection's messages were read, as their sender counts
    bool write_extra(std::uint64_t offset, std::uint32_t value);

    // On another ring's thread, or this one's. False when it is stopped before that, or when `goes` says so, which is asked
    // now and then.
    bool wait_head(std::uint32_t position, const std::function<bool()>& goes = {});
    bool wait_message(std::uint64_t number);

private:
    std::uint32_t* word(std::uint64_t offset) const { return reinterpret_cast<std::uint32_t*>(at_.memory->bytes().data() + offset); }
    void loop(const Run& run);
    bool more();                              // waits for bytes beyond the head
    void report();
    void came(std::uint32_t head);

    std::uint64_t                        number_;
    Layout                               at_;
    std::atomic<std::uint32_t>           head_;
    std::function<void(const Message&)>  said_;
    std::mutex                           mutex_;
    std::condition_variable              changed_;
    std::atomic<int>                     waiting_ { 0 };     // how many are to be told of the head
    std::vector<std::uint32_t>           told_;              // the positions asked for
    std::uint64_t                        messages_ { 0 };
    bool                                 woken_ { false };
    std::atomic<bool>                    stopping_ { false };
};

}  // namespace openhal::gpu

module :private;

namespace openhal::gpu {

std::string Ring::wrong(const Layout& at) {
    if (!at.memory) return "a ring in memory that is not there";
    for (const auto offset : {at.head, at.tail, at.status})
        if (offset % 4 || !at.memory->part(offset, 4)) return "a word of a ring outside its memory";
    if (!std::has_single_bit(at.size) || at.size > 1u << 30 || !at.memory->part(at.buffer, at.size)) return "a ring's bytes outside its memory";
    if (at.extra % 4 || !at.memory->part(at.extra, at.extra_size)) return "a ring's extra words outside its memory";
    return {};
}

void Ring::start(Run run, std::function<void(const Message&)> said) {
    said_ = std::move(said);
    std::atomic_ref(*word(at_.status)).fetch_or(kAlive);
    // It may be waiting in the driver when it is no longer wanted, so nothing waits for the thread: it holds its ring.
    std::thread([self = shared_from_this(), run = std::move(run)] { self->loop(run); }).detach();
    if (at_.report.count()) std::thread([self = shared_from_this()] { self->report(); }).detach();
}

// The writer takes the bit away, and takes this for gone when it does not come back in time: while the ring's own thread waits
// in the driver, too.
void Ring::report() {
    std::unique_lock lock(mutex_);
    while (!changed_.wait_for(lock, at_.report / 2, [&] { return stopping_.load(); })) std::atomic_ref(*word(at_.status)).fetch_or(kAlive);
}

void Ring::loop(const Run& run) {
    std::vector<std::byte> bytes;
    const auto buffer = *at_.memory->part(at_.buffer, at_.size);
    while (more()) {
        const auto head = head_.load(), size = std::atomic_ref(*word(at_.tail)).load() - head;
        if (size > at_.size) {
            said_(provider::Ended{"a ring was written beyond its size"});
            break;
        }
        // Out of shared memory before anything is looked at.
        bytes.resize(size);
        const auto from = head & (static_cast<std::uint32_t>(at_.size) - 1), first = std::min(size, static_cast<std::uint32_t>(at_.size) - from);
        std::memcpy(bytes.data(), buffer.data() + from, first);
        std::memcpy(bytes.data() + first, buffer.data(), size - first);
        if (!run(bytes, [&](std::size_t taken) { came(head_.load() + static_cast<std::uint32_t>(taken)); })) break;
    }
    std::atomic_ref(*word(at_.status)).fetch_or(kFatal);
    stop();
}

bool Ring::more() {
    std::atomic_ref status(*word(at_.status));
    const auto written = [&] { return std::atomic_ref(*word(at_.tail)).load() != head_.load(); };
    while (!stopping_) {
        const auto until = std::chrono::steady_clock::now() + at_.idle;
        do {
            if (stopping_) return false;
            if (written()) return true;
            std::this_thread::yield();
        } while (std::chrono::steady_clock::now() < until);

        // The writer looks at the status after it has written, and this looks for what is written after it has set it: one of
        // the two sees the other. Who is woken looks for the whole time again: a writer says it once in that time.
        std::unique_lock lock(mutex_);
        status.fetch_or(kIdle);
        if (!written()) changed_.wait(lock, [&] { return woken_ || stopping_; });
        woken_ = false;
        status.fetch_and(~kIdle);
    }
    return false;
}

void Ring::came(std::uint32_t head) {
    // Where its writer sees it first: `tell` answers by the other, and who is told looks here at once.
    std::atomic_ref(*word(at_.head)).store(head);
    head_.store(head);
    if (waiting_.load() == 0) return;
    std::vector<std::uint32_t> now;
    {
        const std::lock_guard lock(mutex_);
        std::erase_if(told_, [&](std::uint32_t position) {
            if (!reached(head, position)) return false;
            now.push_back(position);
            return true;
        });
        waiting_ -= static_cast<int>(now.size());
        changed_.notify_all();
    }
    for (const auto position : now) said_(Reached{number_, position});
}

void Ring::tell(std::uint32_t position) {
    {
        const std::lock_guard lock(mutex_);
        ++waiting_;
        if (!reached(head_.load(), position)) return told_.push_back(position);
        --waiting_;
    }
    said_(Reached{number_, position});
}

bool Ring::wait_head(std::uint32_t position, const std::function<bool()>& goes) {
    std::unique_lock lock(mutex_);
    ++waiting_;
    const auto over = [&] { return stopping_ || reached(head_.load(), position); };
    // Something was written, then. The message that is to wake the reader may stand behind this wait on the connection.
    if (!over()) woken_ = true, changed_.notify_all();
    if (!goes) changed_.wait(lock, over);
    else
        while (!changed_.wait_for(lock, std::chrono::milliseconds(50), over)) {
            lock.unlock();
            const bool on = goes();
            lock.lock();
            if (!on) break;
        }
    --waiting_;
    return reached(head_.load(), position);
}

void Ring::message(std::uint64_t number) {
    const std::lock_guard lock(mutex_);
    messages_ = std::max(messages_, number);
    changed_.notify_all();
}

bool Ring::wait_message(std::uint64_t number) {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] { return stopping_ || messages_ >= number; });
    return messages_ >= number;
}

void Ring::wake() {
    const std::lock_guard lock(mutex_);
    woken_ = true;
    changed_.notify_all();
}

void Ring::stop() {
    const std::lock_guard lock(mutex_);
    stopping_ = true;
    changed_.notify_all();
}

bool Ring::write_extra(std::uint64_t offset, std::uint32_t value) {
    if (offset % 4 || offset > at_.extra_size || at_.extra_size - offset < 4) return false;
    std::atomic_ref(*word(at_.extra + offset)).store(value);
    return true;
}

}  // namespace openhal::gpu
