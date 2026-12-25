// openhal.gpu.provider: the conversation of openhal §11 with the program that uses the cards.
export module openhal.gpu.provider;

import std;

export namespace openhal::gpu::provider {

// Serves the program at the other end of an openkal connection until it is gone. What the driver was given to do may not
// have ended then: whoever calls this ends the process.
int serve(std::uintptr_t connection);

// The program `openhal-gpu`: the connection is its input.
int program();

}  // namespace openhal::gpu::provider

module :private;

import openhal.gpu;
import openhal.gpu.loader;
import openhal.gpu.memory;
import openhal.gpu.renderer;
import openkal.conn;
import openkal.stream;
import openkal.types;

namespace openhal::gpu::provider {

namespace {

// One message of the program's: false when the conversation has ended, which has been said.
bool heard(Renderer& renderer, std::span<const std::byte> bytes, std::span<const kal_handle> carried) {
    const auto message = decode(bytes);
    if (!message || carried.size() != handles_of(*message)) {
        renderer.end(message ? "a message without its file" : message.error());
        return false;
    }
    if (const auto* m = std::get_if<Memory>(&*message)) {
        // Memory that cannot be mapped is not there, and the commands that name it say so.
        if (carried[0].kind != kal::kind::file || !m->id) return true;
        if (auto mapped = Shared::map(carried[0].h, m->bytes)) renderer.memories.put(m->id, *std::move(mapped));
        return true;
    }
    if (const auto* m = std::get_if<Forget>(&*message)) return renderer.memories.forget(m->id), true;
    if (const auto* m = std::get_if<Commands>(&*message)) return renderer.commands(m->bytes);
    if (const auto* m = std::get_if<Tell>(&*message)) return renderer.tell(*m);
    renderer.end("a message only a provider says");
    return false;
}

}  // namespace

int serve(std::uintptr_t handle) {
    const kal_conn connection{handle};
    struct Sending {
        std::mutex mutex;
        bool       open { true };    // a ring may have something to say when nobody is there any more
    };
    const auto sending = std::make_shared<Sending>();
    const auto say     = [connection, sending](const Message& message) {
        auto              bytes = encode(message);
        const kal_message out{sizeof(kal_message), bytes.data(), bytes.size(), nullptr, 0};
        kal_uintptr       sent = 0;
        const std::lock_guard lock(sending->mutex);
        if (!sending->open) return;
        kal_conn_send(connection, &out, &sent);    // a program that has gone is found out at the next receive
        if (std::holds_alternative<Ended>(message)) kal_conn_shutdown(connection, static_cast<int>(kal::conn::shut::read));    // which this ends
    };
    const auto renderer = loader().and_then([&](auto get) { return Renderer::open(get, say); });
    if (!renderer) {
        say(Refused{{renderer.error()}});
        return 1;
    }
    say((*renderer)->describe());
    const auto over = [&](int status) {
        (*renderer)->stop();
        const std::lock_guard lock(sending->mutex);
        sending->open = false;
        return status;
    };

    std::array<std::byte, kMaxMessage> bytes;
    std::array<kal_handle, 4>          handles;
    for (bool on = true;;) {
        kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
        if (const int received = kal_conn_recv(connection, &in); received != kal_ok) return over(on && received == kal_err_closed ? 0 : 1);
        const auto carried = std::span<const kal_handle>(handles).first(in.count);
        // What still comes after the end is read and left: a connection closed upon it would take the reason with it.
        on = on && heard(**renderer, std::span(bytes).first(in.len), carried);
        for (const auto& given : carried) kal_close(given);
    }
}

int program() {
    kal_conn user{};
    if (kal_conn_adopt(kal_stdin(), kal::conn::messages_with_handles.bits, &user) != kal_ok) {
        std::println(std::cerr, "openhal-gpu: it is started by a program, with the connection to it as its input (openhal §11)");
        return 2;
    }
    return serve(user.h);
}

}  // namespace openhal::gpu::provider
