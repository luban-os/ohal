// The conversation with whoever runs the machine, over openkal: the same on every system.
module openhal.cpu.kvm;

import std;
import openhal.cpu;
import openkal.conn;
import openkal.fs;
import openkal.map;
import openkal.stream;
import openkal.types;

namespace openhal::cpu::kvm {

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
    }
    void done(const std::expected<void, std::string>& made) const {
        if (!made) return say(Refused{{made.error()}});
        say(Done{});
    }
};

// The memory file the machine made, mapped; the file is released either way.
std::expected<std::span<std::byte>, std::string> mapped(const Create& create, const kal_handle& handle) {
    const std::uint64_t bytes = create.memory_bytes + kRegisterBytes;
    if (handle.kind != kal::kind::file) return std::unexpected("create comes with the memory file");
    const kal_file file{handle.h};
    kal_node_info info{};
    info.self_size = sizeof info;
    void* region = nullptr;
    const bool large_enough = kal_fs_file_info(file, kal::fs::field::size, &info) == kal_ok && info.size >= bytes;
    const bool there = large_enough && kal_map_file(file, 0, bytes, (kal::map::write | kal::map::shared).bits, &region) == kal_ok;
    kal_close(kal_handle{kal::kind::file, file.h});
    if (!there) return std::unexpected("the memory file cannot be mapped at the size asked");
    return std::span(static_cast<std::byte*>(region), static_cast<std::size_t>(bytes));
}

// Whether the machine was made.
bool create(const Link& link, native::Host& host, const Create& asked, std::span<const kal_handle> handles) {
    const auto hello = host.describe();
    std::vector<std::string> why;
    if (asked.processors == 0 || asked.processors > hello.processors)
        why.push_back(std::format("{} processors are asked for, and 1 to {} can be given", asked.processors, hello.processors));
    if (asked.memory_bytes == 0 || asked.memory_bytes % kMemoryUnit || asked.memory_bytes > hello.memory_bytes)
        why.push_back(std::format("{} bytes of memory are asked for: a multiple of {} up to {} can be given",
                                  asked.memory_bytes, kMemoryUnit, hello.memory_bytes));
    if (!std::ranges::contains(hello.modes, asked.start.mode))
        why.push_back(std::format("a processor cannot be started in {} here", name_of(asked.start.mode)));
    if (handles.size() != 1) why.push_back("create comes with the memory file");
    if (!why.empty()) {
        for (const auto& h : handles) kal_close(h);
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
bool heard(const Link& link, native::Host& host, bool& created, const Message& message, std::span<const kal_handle> handles) {
    if (const auto* m = std::get_if<Create>(&message)) {
        if (created) link.say(Refused{{"this provider already holds a machine"}});
        else created = create(link, host, *m, handles);
        return true;
    }
    if (const auto* m = std::get_if<Notify>(&message)) link.event(host.notify(*m));
    else if (const auto* m = std::get_if<Interrupt>(&message)) link.event(host.interrupt(*m));
    else if (const auto* m = std::get_if<Register>(&message)) link.done(host.share(*m));
    else if (std::holds_alternative<Run>(message)) host.run();
    else if (std::holds_alternative<Pause>(message)) { host.pause(); link.say(Paused{}); }
    else if (std::holds_alternative<Stop>(message)) { if (host.stop()) link.say(Ended{End::stopped, "asked to stop"}); }
    else if (const auto* m = std::get_if<Answer>(&message)) host.answer(*m);
    else return false;
    return true;
}

}  // namespace

int serve(std::uintptr_t connection) {
    const Link link{kal_conn{connection}};
    auto host = native::open_host();
    if (!host) {
        link.say(Refused{{host.error()}});
        return 1;
    }
    link.say((*host)->describe());
    std::array<std::byte, kMaxMessage> bytes;
    std::array<kal_handle, 4> handles;
    bool created = false;
    for (;;) {
        kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
        const int received = kal_conn_recv(link.connection, &in);
        if (received == kal_err_closed) break;
        if (received != kal_ok) return 1;
        const auto message = decode(std::span(bytes).first(in.len));
        const auto carried = std::span<const kal_handle>(handles).first(in.count);
        if (!message || carried.size() != handles_of(*message) || !heard(link, **host, created, *message, carried)) return 1;
    }
    (*host)->stop();
    return 0;
}

}  // namespace openhal::cpu::kvm
