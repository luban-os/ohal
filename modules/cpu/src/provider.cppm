// openhal.cpu.provider: what every processors' provider shares (openhal §9).
//
// `serve` is the conversation with whoever runs a machine: it says what can be given, takes the memory the
// machine made, and asks the system's `Host` for the rest. `Processors` is what the processors' threads do
// whatever runs the guest: may they run it, which access waits for an answer, and how the machine ended.
export module openhal.cpu.provider;

import std;
import openhal.cpu;

export namespace openhal::cpu::provider {

// How the processor threads speak: may be called from any of them.
using Say = std::function<void(const Message&)>;

// What one system gives of the conversation. One provider holds one machine.
class Host {
public:
    virtual ~Host() = default;
    virtual Hello describe() const = 0;
    // `memory` is the machine's memory file, mapped: the guest's memory, then the shared registers.
    virtual std::expected<void, std::vector<std::string>> create(const Create& create, std::span<std::byte> memory, Say say) = 0;
    // The openkal stream of a new event, which becomes the conversation's: it is released once it was sent.
    virtual std::expected<std::uintptr_t, std::string> notify(const Notify& notify) = 0;
    virtual std::expected<std::uintptr_t, std::string> interrupt(const Interrupt& interrupt) = 0;
    virtual std::expected<void, std::string> share(const Register& shared) = 0;
    // `memory`, mapped here, is the guest's at `address` from now on, and no longer: also while its processors run. Whether
    // there is some already was looked at.
    virtual std::expected<void, std::string> place(std::uint64_t address, std::span<std::byte> memory) = 0;
    virtual std::expected<void, std::string> withdraw(std::uint64_t address, std::span<std::byte> memory) = 0;
    virtual void run() = 0;
    virtual void pause() = 0;                       // returns when no processor runs guest code
    virtual void answer(const Answer& answer) = 0;
    // Ends the processors; true when the machine had not ended by itself.
    virtual bool stop() = 0;
};

// Opens the hypervisor and gives up what rights can be given up before a machine is asked for. The error
// says why no machine can be given here.
using Open = std::expected<std::unique_ptr<Host>, std::string> (*)();

// Serves one machine over the message connection `connection` (openkal.conn's handle) until the machine
// has ended and the connection is closed. The provider program's exit status.
int serve(std::uintptr_t connection, Open open);

// A provider program: `serve` of the connection it was started with as its input.
int program(std::string_view name, Open open);

// The processors of a machine, each on a thread of its own: whether they may run the guest's code, the
// access each waits to have answered, and the machine's end.
class Processors {
public:
    // What one system does for a processor, from any thread and under this object's lock. Neither is called
    // once `stop` has returned: what they reach into may be deleted then.
    struct Binding {
        std::function<void(std::uint32_t processor)> leave;    // brings it out of guest code; it stays out until `admit`
        std::function<void(std::uint32_t processor)> admit;    // it may enter guest code again; may be empty
    };
    explicit Processors(Binding binding) : binding_(std::move(binding)) {}
    Processors(const Processors&) = delete;
    ~Processors() { stop(); }

    void say_to(Say say) { say_ = std::move(say); }

    // A thread for each of `count` processors: `prepare` makes its processor there, and where every one was made
    // `execute` runs it, which begins with `may_run`. Returns once no processor runs guest code.
    std::expected<void, std::string> start(std::uint32_t count, std::function<std::expected<void, std::string>(std::uint32_t)> prepare,
                                           std::function<void(std::uint32_t)> execute);
    std::uint32_t size() const { return static_cast<std::uint32_t>(all_.size()); }
    bool ran() const;    // `run` was called

    void run();
    void pause();        // returns when no processor runs guest code
    // The value an access waits for. An answer that none waits for ends the machine as a fault: kept, it would
    // answer the next access, and every later one would be one behind.
    void answer(const Answer& answer);
    bool stop();         // true when the machine had not ended by itself

    // From a processor's thread.
    bool may_run(std::uint32_t processor);    // parks while paused; false once the machine is ending
    // Parks until `ready` (called under this object's lock, when `wake` is) says so and the machine is not
    // paused; false once it is ending. With `deadline`, returns true then too.
    bool wait(std::uint32_t processor, const std::function<bool()>& ready,
              std::optional<std::chrono::steady_clock::time_point> deadline = {});
    void wake();
    // The answer's value; zero once ending, and nothing is asked then: nothing follows `ended`.
    std::uint64_t ask(std::uint32_t processor, Access access);
    void end(End how, std::string reason);                        // said once, and the processors stop

private:
    struct Processor {
        std::thread                  thread;
        bool                         held { false };    // parked, asking, or gone: not running guest code
        bool                         asking { false };    // an access of it is unanswered
        std::optional<std::uint64_t> answer;
    };
    void leave_all();
    bool all_held() const;

    Binding                  binding_;
    Say                      say_;
    std::vector<Processor>   all_;
    mutable std::mutex       mutex_;
    std::condition_variable  changed_;
    bool                     paused_ { true };
    bool                     ran_ { false };
    bool                     stopping_ { false };
    bool                     ended_ { false };
    bool                     gone_ { false };    // the threads are joined: nothing is brought out any more
};

// The shared registers and the notify addresses of the conversation, for a provider whose hypervisor does
// not answer them by itself.
class Registers {
public:
    // Where the shared registers lie, before `share`.
    void at(std::span<std::byte> registers) { registers_ = registers; }
    std::expected<void, std::string> share(const Register& shared);
    // A write of `size` bytes at `address` calls `signal`, and does not wait.
    void notify(std::uint64_t address, std::uint32_t size, std::function<void()> signal);
    // True when the access was answered here: `value` is what is written, or becomes what is read.
    bool answer(std::uint64_t address, std::uint32_t size, bool write, std::uint64_t& value) const;

private:
    struct Shared { RegisterKind kind; std::uint32_t* word; };
    struct Notified { std::uint32_t size; std::function<void()> signal; };

    mutable std::shared_mutex       mutex_;
    std::span<std::byte>            registers_;
    std::map<std::uint64_t, Shared> shared_;
    std::map<std::uint64_t, Notified> notified_;
};

// The events of a provider whose hypervisor takes none: a pipe each (openkal.process), whose far end is the
// conversation's to send, and a thread each, so that no processor waits for the machine.
class Events {
public:
    struct Notifier {
        std::uintptr_t        stream { 0 };    // the machine reads eight bytes from it
        std::function<void()> signal;          // from any thread, without waiting; signals gather
    };

    Events();
    Events(const Events&) = delete;
    ~Events();    // after it, `arrived` is not called

    std::expected<Notifier, std::string> notifier();
    // The stream the machine writes eight bytes to; `arrived` is called from a thread of this object's for what
    // had arrived, however many signals that was.
    std::expected<std::uintptr_t, std::string> interrupt(std::function<void()> arrived);

private:
    struct Gate {
        std::mutex mutex;
        bool       open { true };
    };
    std::shared_ptr<Gate>              gate_;
    std::vector<std::function<void()>> quit_;    // what ends a notifier's thread
};

// What `create` of a machine asks beyond what `hello` offers, one reason each.
std::vector<std::string> beyond(const Create& create, const Hello& hello);

}  // namespace openhal::cpu::provider

module :private;

import openkal.conn;
import openkal.fs;
import openkal.map;
import openkal.process;
import openkal.stream;
import openkal.types;

namespace openhal::cpu::provider {

namespace {

struct Link {
    kal_conn connection;

    void say(const Message& message, const kal_handle* handle = nullptr) const {
        auto bytes = encode(message);
        kal_handle carried = handle ? *handle : kal_handle{};
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), &carried, handle ? 1u : 0u};
        kal_uintptr sent = 0;
        kal_conn_send(connection, &out, &sent);    // a machine that has gone is found out at the next receive
    }
    void event(const std::expected<std::uintptr_t, std::string>& made) const {
        if (!made) return say(Refused{{made.error()}});
        const kal_handle stream{kal::kind::stream, *made};
        say(Event{}, &stream);
        kal_close(kal_handle{kal::kind::stream_owned, *made});    // the machine holds its own
    }
    void done(const std::expected<void, std::string>& made) const {
        if (!made) return say(Refused{{made.error()}});
        say(Done{});
    }
};

// The memory file the machine made, mapped.
std::expected<std::span<std::byte>, std::string> mapped(const Create& create, const kal_handle& handle) {
    const std::uint64_t bytes = create.memory_bytes + kRegisterBytes;
    if (handle.kind != kal::kind::file) return std::unexpected("create comes with the memory file");
    const kal_file file{handle.h};
    kal_node_info info{};
    info.self_size = sizeof info;
    void* region = nullptr;
    const bool large_enough = kal_fs_file_info(file, kal::fs::field::size, &info) == kal_ok && info.size >= bytes;
    const bool there = large_enough && kal_map_file(file, 0, bytes, (kal::map::write | kal::map::shared).bits, &region) == kal_ok;
    if (!there) return std::unexpected("the memory file cannot be mapped at the size asked");
    return std::span(static_cast<std::byte*>(region), static_cast<std::size_t>(bytes));
}

// The machine as the conversation has it: how much memory it began with, and what was placed beside that since.
struct Held {
    bool                                          created { false };
    std::uint64_t                                 memory_bytes { 0 };
    std::map<std::uint64_t, std::span<std::byte>> placed;

    // Whether some of the guest's memory lies there.
    bool taken(std::uint64_t address, std::uint64_t bytes) const {
        const auto low  = std::min(memory_bytes, kLowMemoryEnd);
        const auto over = [&](std::uint64_t from, std::uint64_t size) { return address < from + size && from < address + bytes; };
        return over(0, low) || over(kHighMemoryStart, memory_bytes - low) || std::ranges::any_of(placed, [&](const auto& p) { return over(p.first, p.second.size()); });
    }
    std::expected<void, std::string> place(Host& host, const Place& asked, const kal_handle& file);
    std::expected<void, std::string> withdraw(Host& host, const Withdraw& asked);
};

std::expected<void, std::string> Held::place(Host& host, const Place& asked, const kal_handle& file) {
    constexpr std::uint64_t kMost = 1ull << 40;
    if (!created) return std::unexpected("memory is placed in a machine");
    if (asked.bytes == 0 || asked.bytes > kMost || asked.address > ~0ull - asked.bytes || taken(asked.address, asked.bytes))
        return std::unexpected(std::format("{} bytes cannot be placed at 0x{:x}: there is memory, or no such address", asked.bytes, asked.address));
    void* region = nullptr;
    if (file.kind != kal::kind::file || kal_map_file(kal_file{file.h}, 0, asked.bytes, (kal::map::write | kal::map::shared).bits, &region) != kal_ok)
        return std::unexpected("the file cannot be mapped at the size asked");
    const std::span memory(static_cast<std::byte*>(region), static_cast<std::size_t>(asked.bytes));
    const auto made = host.place(asked.address, memory);
    if (made) placed.emplace(asked.address, memory);
    else kal_map_release(region, asked.bytes);
    return made;
}

std::expected<void, std::string> Held::withdraw(Host& host, const Withdraw& asked) {
    const auto at = placed.find(asked.address);
    if (at == placed.end()) return std::unexpected(std::format("no memory was placed at 0x{:x}", asked.address));
    const auto gone = host.withdraw(at->first, at->second);
    if (!gone) return gone;
    kal_map_release(at->second.data(), at->second.size());
    placed.erase(at);
    return {};
}

// Whether the machine was made.
bool create(const Link& link, Host& host, const Create& asked, std::span<const kal_handle> handles) {
    auto why = beyond(asked, host.describe());
    if (handles.size() != 1) why.push_back("create comes with the memory file");
    if (!why.empty()) {
        link.say(Refused{std::move(why)});
        return false;
    }
    const auto memory = mapped(asked, handles.front());
    if (!memory) {
        link.say(Refused{{memory.error()}});
        return false;
    }
    const auto made = host.create(asked, *memory, [link](const Message& m) { link.say(m); });
    if (made) link.say(Created{});
    else link.say(Refused{made.error()});
    return made.has_value();
}

// One message of the machine's; false when it is not one a machine says.
bool heard(const Link& link, Host& host, Held& held, const Message& message, std::span<const kal_handle> handles) {
    if (const auto* m = std::get_if<Create>(&message)) {
        if (held.created) link.say(Refused{{"this provider already holds a machine"}});
        else if ((held.created = create(link, host, *m, handles))) held.memory_bytes = m->memory_bytes;
        return true;
    }
    if (const auto* m = std::get_if<Notify>(&message)) link.event(host.notify(*m));
    else if (const auto* m = std::get_if<Interrupt>(&message)) link.event(host.interrupt(*m));
    else if (const auto* m = std::get_if<Register>(&message)) link.done(host.share(*m));
    else if (const auto* m = std::get_if<Place>(&message)) link.done(held.place(host, *m, handles.front()));
    else if (const auto* m = std::get_if<Withdraw>(&message)) link.done(held.withdraw(host, *m));
    else if (std::holds_alternative<Run>(message)) host.run();
    else if (std::holds_alternative<Pause>(message)) { host.pause(); link.say(Paused{}); }
    else if (std::holds_alternative<Stop>(message)) { if (host.stop()) link.say(Ended{End::stopped, "asked to stop"}); }
    else if (const auto* m = std::get_if<Answer>(&message)) host.answer(*m);
    else return false;
    return true;
}

}  // namespace

std::vector<std::string> beyond(const Create& create, const Hello& hello) {
    std::vector<std::string> why;
    if (create.processors == 0 || create.processors > hello.processors)
        why.push_back(std::format("{} processors are asked for, and 1 to {} can be given", create.processors, hello.processors));
    if (create.memory_bytes == 0 || create.memory_bytes % kMemoryUnit || create.memory_bytes > hello.memory_bytes)
        why.push_back(std::format("{} bytes of memory are asked for: a multiple of {} up to {} can be given",
                                  create.memory_bytes, kMemoryUnit, hello.memory_bytes));
    if (!std::ranges::contains(hello.modes, create.start.mode))
        why.push_back(std::format("a processor cannot be started in {} here", name_of(create.start.mode)));
    return why;
}

int serve(std::uintptr_t connection, Open open) {
    const Link link{kal_conn{connection}};
    auto host = open();
    if (!host) {
        link.say(Refused{{host.error()}});
        return 1;
    }
    link.say((*host)->describe());
    std::array<std::byte, kMaxMessage> bytes;
    std::array<kal_handle, 4> handles;
    Held held;
    for (;;) {
        kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
        const int received = kal_conn_recv(link.connection, &in);
        if (received == kal_err_closed) break;
        if (received != kal_ok) {
            std::println(std::cerr, "a machine's message was not received (openkal {})", received);
            return 1;
        }
        const auto message = decode(std::span(bytes).first(in.len));
        const auto carried = std::span<const kal_handle>(handles).first(in.count);
        const bool taken = message && carried.size() == handles_of(*message) && heard(link, **host, held, *message, carried);
        // Nothing a message carries outlives it (the memory file is mapped by then), whatever became of it.
        for (const auto& handle : carried) kal_close(handle);
        if (!taken) {
            std::println(std::cerr, "a machine's message was not taken: {}", message ? std::format("it came with {} handles", carried.size()) : message.error());
            return 1;
        }
    }
    (*host)->stop();
    return 0;
}

int program(std::string_view name, Open open) {
    kal_conn machine{};
    if (kal_conn_adopt(kal_stdin(), kal::conn::messages_with_handles.bits, &machine) != kal_ok) {
        std::println(std::cerr, "{}: it is started by a machine, with the connection to it as its input (openhal §9.9)", name);
        return 2;
    }
    return serve(machine.h, open);
}

std::expected<void, std::string> Processors::start(std::uint32_t count,
                                                   std::function<std::expected<void, std::string>(std::uint32_t)> prepare,
                                                   std::function<void(std::uint32_t)> execute) {
    all_ = std::vector<Processor>(count);
    std::vector<std::expected<void, std::string>> made(count);
    std::uint32_t told = 0;
    bool abandon = false, known = false;
    std::unique_lock lock(mutex_);
    for (std::uint32_t i = 0; i < count; ++i)
        all_[i].thread = std::thread([this, i, &made, &told, &abandon, &known, &prepare, execute] {
            auto result = prepare(i);
            {
                std::unique_lock ready(mutex_);
                made[i] = std::move(result);
                ++told;
                changed_.notify_all();
                changed_.wait(ready, [&] { return known || stopping_; });
                if (abandon || stopping_) {
                    all_[i].held = true;
                    changed_.notify_all();
                    return;
                }
            }
            execute(i);
        });
    changed_.wait(lock, [&] { return told == count; });
    const auto failed = std::ranges::find_if(made, [](const auto& m) { return !m.has_value(); });
    abandon = failed != made.end();
    known = true;
    changed_.notify_all();
    changed_.wait(lock, [&] { return all_held(); });
    if (abandon) return std::unexpected(failed->error());
    return {};
}

bool Processors::ran() const {
    const std::lock_guard lock(mutex_);
    return ran_;
}

void Processors::run() {
    const std::lock_guard lock(mutex_);
    if (stopping_ || all_.empty()) return;
    ran_ = true;
    paused_ = false;
    for (std::uint32_t i = 0; binding_.admit && i < size(); ++i) binding_.admit(i);
    changed_.notify_all();
}

void Processors::pause() {
    std::unique_lock lock(mutex_);
    paused_ = true;
    leave_all();
    changed_.wait(lock, [&] { return stopping_ || all_held(); });
}

void Processors::answer(const Answer& answer) {
    {
        const std::lock_guard lock(mutex_);
        if (all_.empty()) return;    // no machine was made, so nothing was asked
        if (answer.processor < all_.size() && std::exchange(all_[answer.processor].asking, false)) {
            all_[answer.processor].answer = answer.value;
            changed_.notify_all();
            return;
        }
    }
    end(End::fault, std::format("an answer for processor {} that no access waits for", answer.processor));
}

bool Processors::stop() {
    bool first = false;
    {
        const std::lock_guard lock(mutex_);
        first = !std::exchange(ended_, true);
        stopping_ = true;
        leave_all();
        changed_.notify_all();
    }
    for (auto& p : all_)
        if (p.thread.joinable()) p.thread.join();
    const std::lock_guard lock(mutex_);
    gone_ = true;
    return first;
}

bool Processors::may_run(std::uint32_t processor) {
    auto& p = all_[processor];
    std::unique_lock lock(mutex_);
    while (paused_ && !stopping_) {
        p.held = true;
        changed_.notify_all();
        changed_.wait(lock);
    }
    p.held = stopping_;
    if (stopping_) changed_.notify_all();
    return !stopping_;
}

bool Processors::wait(std::uint32_t processor, const std::function<bool()>& ready,
                      std::optional<std::chrono::steady_clock::time_point> deadline) {
    auto& p = all_[processor];
    std::unique_lock lock(mutex_);
    p.held = true;
    changed_.notify_all();
    bool timed_out = false;
    while (!stopping_ && (paused_ || (!ready() && !timed_out))) {
        if (deadline && !paused_) timed_out = changed_.wait_until(lock, *deadline) == std::cv_status::timeout;
        else changed_.wait(lock);
    }
    p.held = stopping_;
    if (stopping_) changed_.notify_all();
    return !stopping_;
}

void Processors::wake() {
    const std::lock_guard lock(mutex_);
    changed_.notify_all();
}

std::uint64_t Processors::ask(std::uint32_t processor, Access access) {
    auto& p = all_[processor];
    access.processor = processor;
    std::unique_lock lock(mutex_);
    if (!ended_) {    // under the lock, as `ended` is said
        p.asking = true;
        say_(access);
    }
    p.held = true;
    changed_.notify_all();
    changed_.wait(lock, [&] { return p.answer.has_value() || stopping_; });
    p.held = false;
    p.asking = false;
    return std::exchange(p.answer, std::nullopt).value_or(0);
}

void Processors::end(End how, std::string reason) {
    const std::lock_guard lock(mutex_);
    stopping_ = true;
    if (std::exchange(ended_, true)) return;
    say_(Ended{how, std::move(reason)});
    leave_all();
    changed_.notify_all();
}

void Processors::leave_all() {
    if (gone_) return;
    for (std::uint32_t i = 0; i < size(); ++i) binding_.leave(i);
}

bool Processors::all_held() const {
    return std::ranges::all_of(all_, [](const Processor& p) { return p.held; });
}

std::expected<void, std::string> Registers::share(const Register& shared) {
    const std::unique_lock lock(mutex_);
    if (shared.offset % 4 || registers_.size() < 4 || shared.offset > registers_.size() - 4)
        return std::unexpected("a shared register is a word of the machine's registers, named before it runs");
    shared_[shared.address] = {shared.kind, reinterpret_cast<std::uint32_t*>(registers_.data() + shared.offset)};
    return {};
}

void Registers::notify(std::uint64_t address, std::uint32_t size, std::function<void()> signal) {
    const std::unique_lock lock(mutex_);
    notified_[address] = {size, std::move(signal)};
}

bool Registers::answer(std::uint64_t address, std::uint32_t size, bool write, std::uint64_t& value) const {
    const std::shared_lock lock(mutex_);
    if (const auto at = notified_.find(address); write && at != notified_.end() && at->second.size == size) {
        at->second.signal();
        return true;
    }
    const auto at = shared_.find(address);
    if (at == shared_.end() || size != 4) return false;
    const std::atomic_ref<std::uint32_t> word(*at->second.word);
    if (at->second.kind == RegisterKind::read && !write) {
        value = word.load();
        return true;
    }
    if (at->second.kind == RegisterKind::write_clears && write) {
        word.fetch_and(~static_cast<std::uint32_t>(value));
        return true;
    }
    return false;
}

namespace {

// A pipe's two ends: the reading one, then the writing one.
std::expected<std::pair<kal_stream, kal_stream>, std::string> pipe() {
    kal_stream reading{}, writing{};
    if (const int r = kal_process_pipe(&reading, &writing); r != kal_ok)
        return std::unexpected(std::format("no pipe for an event (openkal condition {})", r));
    return std::pair{reading, writing};
}

}  // namespace

Events::Events() : gate_(std::make_shared<Gate>()) {}

std::expected<Events::Notifier, std::string> Events::notifier() {
    const auto ends = pipe();
    if (!ends) return std::unexpected(ends.error());
    struct Pending {
        std::mutex              mutex;
        std::condition_variable changed;
        bool                    signalled { false }, quit { false };
    };
    auto pending = std::make_shared<Pending>();
    std::thread([pending, out = ends->second] {
        for (;;) {
            {
                std::unique_lock lock(pending->mutex);
                pending->changed.wait(lock, [&] { return pending->signalled || pending->quit; });
                if (pending->quit) break;
                pending->signalled = false;
            }
            const std::uint64_t one = 1;
            if (kal_stream_write(out, &one, sizeof one) != sizeof one) break;    // the machine has gone
        }
        kal_close(kal_handle{kal::kind::stream_owned, out.h});
    }).detach();
    const auto tell = [pending](bool quit) {
        const std::lock_guard lock(pending->mutex);
        (quit ? pending->quit : pending->signalled) = true;
        pending->changed.notify_one();
    };
    quit_.push_back([tell] { tell(true); });
    return Notifier{ends->first.h, [tell] { tell(false); }};
}

std::expected<std::uintptr_t, std::string> Events::interrupt(std::function<void()> arrived) {
    const auto ends = pipe();
    if (!ends) return std::unexpected(ends.error());
    std::thread([gate = gate_, in = ends->first, arrived = std::move(arrived)] {
        std::array<std::byte, 512> signals;
        while (kal_stream_read(in, signals.data(), signals.size()) > 0) {
            const std::lock_guard lock(gate->mutex);
            if (gate->open) arrived();
        }
        kal_close(kal_handle{kal::kind::stream_owned, in.h});
    }).detach();
    return ends->second.h;
}

Events::~Events() {
    for (const auto& quit : quit_) quit();
    const std::lock_guard lock(gate_->mutex);
    gate_->open = false;
}

}  // namespace openhal::cpu::provider
