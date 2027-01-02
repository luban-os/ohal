// openhal.gpu.provider: the conversation of openhal §11 with the program that uses the cards.
export module openhal.gpu.provider;

import std;

export namespace openhal::gpu {

// Serves the program at the other end of an openkal connection until it is gone. What the driver was given to do may not
// have ended then: whoever calls this ends the process.
int serve(std::uintptr_t connection);

// The program `openhal-gpu`: the connection is its input.
int program();

}  // namespace openhal::gpu

module :private;

import openhal.gpu;
import openhal.gpu.loader;
import openhal.gpu.memory;
import openhal.gpu.renderer;
import openkal.conn;
import openkal.event;
import openkal.stream;
import openkal.types;

namespace openhal::gpu {

namespace {

using Send = std::function<void(const Message&, std::uintptr_t file)>;

// One message of the program's: false when the conversation has ended, which has been said.
bool heard(Renderer& renderer, const Send& send, std::span<const std::byte> bytes, std::span<const kal_handle> carried) {
    const auto message = decode(bytes);
    const auto misfit = [&](std::string why) { return renderer.end(std::move(why)), false; };
    if (!message) return misfit(message.error());
    if (carried.size() != handles_of(*message)) return misfit("a message without its file");
    if (const auto* m = std::get_if<provider::Memory>(&*message)) {
        if (m->memory == 0 || renderer.memories.holds(m->memory)) return misfit(std::format("a memory cannot have the number {}", m->memory));
        // Memory that cannot be mapped is not there, and the commands that name it say so.
        auto mapped = Shared::map(carried[0].kind == kal::kind::file ? carried[0].h : 0, m->bytes);
        renderer.memories.put(m->memory, mapped ? *std::move(mapped) : nullptr);
        return true;
    }
    if (const auto* m = std::get_if<provider::Forget>(&*message))
        return renderer.memories.forget(m->memory) || misfit(std::format("there is no memory {}", m->memory));
    if (const auto* m = std::get_if<Commands>(&*message)) return renderer.commands(m->bytes);
    if (const auto* m = std::get_if<Tell>(&*message)) return renderer.tell(*m);
    if (const auto* m = std::get_if<Fence>(&*message)) return renderer.fence(*m);
    if (const auto* m = std::get_if<Lend>(&*message)) {
        if (const auto lent = renderer.lend(*m)) send(Lent{m->memory, (*lent)->bytes().size()}, (*lent)->file());
        else send(Kept{m->memory, lent.error()}, 0);
        return true;
    }
    return misfit("a message only a provider says");
}

}  // namespace

namespace {

// The program's messages, one after another. While one that has been taken makes the connection wait, `there` reads on: what
// comes is kept, and that the program has gone is seen.
class Incoming {
public:
    struct Message {
        std::vector<std::byte>    bytes;
        std::array<kal_handle, 4> handles {};
        std::size_t               carried { 0 };
        ~Message() { for (std::size_t i = 0; i < carried; ++i) kal_close(handles[i]); }
    };

    explicit Incoming(kal_conn connection) : connection_(connection) { opened_ = kal_event_open(&queue_) == kal_ok; }
    ~Incoming() {
        if (asked_ && !over_) {
            kal_completion last{.size = sizeof(kal_completion)};
            kal_event_cancel(queue_, 1);
            kal_event_wait(queue_, &last, 1, kal::event::forever);
        }
        if (opened_) kal::event::close(queue_);
    }
    Incoming(const Incoming&) = delete;

    // The next; nothing when there is none any more, and `ended` says how that was.
    std::unique_ptr<Message> next() {
        if (kept_.empty()) {
            if (over_) return nullptr;
            if (!asked_) {
                const int received = kal_conn_recv(connection_, offer());
                if (received != kal_ok) return over(received), nullptr;
                keep(room_.len, room_.count);
            }
            else if (!answered(kal::event::forever)) return nullptr;
        }
        auto first = std::move(kept_.front());
        kept_.pop_front();
        bytes_kept_ -= first->bytes.size();
        return first;
    }
    // Whether the program is there. One that says more than may be kept while it waits for itself is not waited for.
    bool there() {
        while (opened_ && !over_ && bytes_kept_ < kMost && kept_.size() < kMost / 1024) {
            if (!asked_) {
                const int asked = kal_event_recv(queue_, connection_, offer(), 1);
                if (asked == kal_err_not_supported) return true;    // no such waiting here: it is noticed later
                if (asked != kal_ok) return over(asked), false;
                asked_ = true;
            }
            if (!answered(0)) return !over_;
        }
        return !over_ && !opened_;
    }
    int ended() const { return ended_; }

private:
    static constexpr std::size_t kMost = 16u << 20;

    kal_message* offer() {
        room_ = {sizeof(kal_message), bytes_.data(), bytes_.size(), handles_.data(), handles_.size()};
        return &room_;
    }
    void over(int how) { over_ = true, ended_ = how; }
    void keep(std::size_t length, std::size_t carried) {
        auto message = std::make_unique<Message>();
        message->bytes.assign(bytes_.begin(), bytes_.begin() + static_cast<std::ptrdiff_t>(length));
        message->handles = handles_, message->carried = std::min(carried, handles_.size());
        bytes_kept_ += length;
        kept_.push_back(std::move(message));
    }
    // What was asked of the queue has come.
    bool answered(std::uint64_t within) {
        kal_completion done{.size = sizeof(kal_completion)};
        if (kal_event_wait(queue_, &done, 1, within) != 1) return false;
        asked_ = false;
        if (done.result < 0) return over(static_cast<int>(-done.result)), false;
        if (done.result == 0 && done.count == 0) return over(kal_err_closed), false;
        return keep(static_cast<std::size_t>(done.result), done.count), true;
    }

    kal_conn                             connection_;
    kal_event                            queue_ {};
    bool                                 opened_ { false }, asked_ { false }, over_ { false };
    int                                  ended_ { kal_ok };
    std::array<std::byte, wire::kMaxMessage>   bytes_;
    std::array<kal_handle, 4>            handles_ {};
    kal_message                          room_ {};
    std::deque<std::unique_ptr<Message>> kept_;
    std::size_t                          bytes_kept_ { 0 };
};

}  // namespace

int serve(std::uintptr_t handle) {
    const kal_conn connection{handle};
    struct Sending {
        std::mutex mutex;
        bool       open { true };    // a ring may have something to say when nobody is there any more
    };
    const auto sending = std::make_shared<Sending>();
    const auto send    = [connection, sending](const Message& message, std::uintptr_t file) {
        auto              bytes = encode(message);
        kal_handle        handle{kal::kind::file, file};
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), &handle, static_cast<kal_uintptr>(handles_of(message))};
        kal_uintptr       sent = 0;
        const std::lock_guard lock(sending->mutex);
        if (!sending->open) return;
        kal_conn_send(connection, &out, &sent);    // a program that has gone is found out at the next receive
        if (std::holds_alternative<provider::Ended>(message)) kal_conn_shutdown(connection, static_cast<int>(kal::conn::shut::read));    // which this ends
    };
    const auto say      = [send](const Message& message) { send(message, 0); };
    const auto incoming = std::make_shared<Incoming>(connection);
    const auto renderer = loader().and_then([&](auto get) { return Renderer::open(get, say, [incoming] { return incoming->there(); }); });
    if (!renderer) {
        say(provider::Refused{{renderer.error()}});
        return 1;
    }
    // Every card there is, for all that Vulkan does on one: which they are is what the commands answer.
    say(provider::Hello{.interfaces = {std::string(kInterface)}, .parts = {std::string(part::render), std::string(part::compute)}, .memory_unit = Shared::unit()});
    say((*renderer)->describe());
    // The drivers are loaded while the program goes on to its first instance, which waits for them.
    const std::jthread early{[at = *renderer] { at->prepare(); }};
    const auto over = [&](int status) {
        (*renderer)->stop();
        const std::lock_guard lock(sending->mutex);
        sending->open = false;
        return status;
    };

    for (bool on = true;;) {
        const auto message = incoming->next();
        if (!message) return over(on && incoming->ended() == kal_err_closed ? 0 : 1);
        // What still comes after the end is read and left: a connection closed upon it would take the reason with it.
        on = on && heard(**renderer, send, message->bytes, std::span(message->handles).first(message->carried));
    }
}

int program() {
    kal_conn user{};
    if (kal_conn_adopt(kal_stdin(), kal::conn::messages_with_handles.bits, &user) != kal_ok) {
        std::println(std::cerr, "openhal-gpu: it is started by a program, with the connection to it as its input (openhal §11)");
        return 2;
    }
    leave_out_drivers();
    return serve(user.h);
}

}  // namespace openhal::gpu
