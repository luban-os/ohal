// openhal.display.x11, on Linux; elsewhere there is no such server.
module;
#ifdef __linux__
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

module openhal.display.x11;

import std;
import openkal.stream;
import openkal.types;

namespace openhal::display {

#ifdef __linux__

namespace {

// The little of Xlib and xcb that is used, as both have it for good.
struct Extension { const char* name; int number; };
struct Request { std::size_t parts; Extension* extension; std::uint8_t opcode; std::uint8_t is_void; };
struct Cookie { unsigned sequence; };
struct Event { int type; unsigned long serial; int sent; void* display; unsigned long drawable; };    // XShmCompletionEvent, as far as it is read
constexpr int kChecked = 1;

struct AttachFile { std::uint8_t major, minor; std::uint16_t length; std::uint32_t segment; std::uint8_t only_read, pad[3]; };
struct Detach { std::uint8_t major, minor; std::uint16_t length; std::uint32_t segment; };
struct Put {
    std::uint8_t  major, minor;
    std::uint16_t length;
    std::uint32_t window, context;
    std::uint16_t all_width, all_height, from_x, from_y, width, height;
    std::int16_t  to_x, to_y;
    std::uint8_t  depth, format, says, pad;
    std::uint32_t segment, offset;
};
static_assert(sizeof(AttachFile) == 12 && sizeof(Detach) == 8 && sizeof(Put) == 40);

}  // namespace

struct Shares::State {
    void*     display { nullptr };
    void*     connection { nullptr };
    int       read { 0 };    // the event's number
    Extension extension { "MIT-SHM", 0 };

    std::uint32_t (*generate)(void*) { nullptr };
    unsigned (*send)(void*, int, iovec*, const Request*) { nullptr };
    unsigned (*send_with)(void*, int, iovec*, const Request*, unsigned, int*) { nullptr };
    void* (*check)(void*, Cookie) { nullptr };
    int (*flush)(void*) { nullptr };
    void* (*context)(void*, unsigned long, unsigned long, void*) { nullptr };
    unsigned long (*number_of)(void*) { nullptr };
    int (*release)(void*, void*) { nullptr };

    // The server's own of each memory, for as long as somebody here has the memory; 0 where it does not take it.
    struct Segment { std::weak_ptr<link::Shared> of; std::uint32_t number { 0 }; };
    std::map<const link::Shared*, Segment> segments;
    std::map<unsigned long, void*>         contexts;

    template <class R> unsigned says(const R& request, std::uint8_t minor, int flags = 0, int* file = nullptr) {
        // Two places before the first are xcb's.
        std::array<iovec, 4> parts{};
        R                    sent = request;
        parts[2] = {&sent, sizeof sent};
        const Request about{1, &extension, minor, 1};
        return file ? send_with(connection, flags, &parts[2], &about, 1, file) : send(connection, flags, &parts[2], &about);
    }
    // openkal-linux's stream is the descriptor.
    static int descriptor(const link::Shared& memory) { return static_cast<int>(kal_stream_of(kal_handle{kal::kind::file, memory.file().file()}).h); }
    std::uint32_t segment(const std::shared_ptr<link::Shared>& memory) {
        std::erase_if(segments, [&](const auto& each) {
            if (!each.second.of.expired()) return false;
            if (each.second.number) says(Detach{.segment = each.second.number}, 2);
            return true;
        });
        const auto [at, is_new] = segments.try_emplace(memory.get());
        if (!is_new) return at->second.number;
        at->second.of = memory;
        // Who made the memory may not make it shorter from now on, where it can be held to that. The library closes the file it sends.
        ::fcntl(descriptor(*memory), F_ADD_SEALS, F_SEAL_SHRINK);
        int file = ::fcntl(descriptor(*memory), F_DUPFD_CLOEXEC, 3);
        if (file < 0) return 0;
        const auto number = generate(connection);
        const auto asked = says(AttachFile{.segment = number, .only_read = 1}, 6, kChecked, &file);
        if (void* const error = asked ? check(connection, {asked}) : nullptr; error || !asked) return std::free(error), 0;
        return at->second.number = number;
    }
};

std::unique_ptr<Shares> Shares::upon(void* display, const Found& found) {
    auto       s = std::make_unique<State>();
    bool       all = display != nullptr;
    const auto find = [&](auto& function, const char* name) { all = all && (function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(found(name))) != nullptr; };
    void* (*connection_of)(void*) = nullptr;
    int (*socket_of)(void*) = nullptr;
    int (*there)(void*) = nullptr;
    int (*version)(void*, int*, int*, int*) = nullptr;
    int (*first_event)(void*) = nullptr;
    find(connection_of, "XGetXCBConnection"), find(socket_of, "xcb_get_file_descriptor");
    find(there, "XShmQueryExtension"), find(version, "XShmQueryVersion"), find(first_event, "XShmGetEventBase");
    find(s->generate, "xcb_generate_id"), find(s->send, "xcb_send_request"), find(s->send_with, "xcb_send_request_with_fds"), find(s->check, "xcb_request_check"), find(s->flush, "xcb_flush");
    find(s->context, "XCreateGC"), find(s->number_of, "XGContextFromGC"), find(s->release, "XFreeGC");
    if (!all) return nullptr;
    // A file goes through a socket of this machine alone.
    s->display = display, s->connection = connection_of(display);
    sockaddr_storage at{};
    socklen_t        size = sizeof at;
    if (!s->connection || ::getsockname(socket_of(s->connection), reinterpret_cast<sockaddr*>(&at), &size) != 0 || at.ss_family != AF_UNIX) return nullptr;
    int major = 0, minor = 0, pictures = 0;
    if (!there(display) || !version(display, &major, &minor, &pictures) || std::pair{major, minor} < std::pair{1, 2}) return nullptr;
    s->read = first_event(display);
    return std::unique_ptr<Shares>{new Shares{std::move(s)}};
}

Shares::Shares(std::unique_ptr<State> state) : state_{std::move(state)} {}
Shares::~Shares() {
    for (const auto& [window, context] : state_->contexts) state_->release(state_->display, context);
}

bool Shares::puts(unsigned long window, unsigned depth, const Picture& picture, std::span<const Rect> changed) {
    auto& s = *state_;
    if (changed.empty() || picture.stride % 4 != 0 || picture.stride / 4 > 32767 || picture.height > 32767 || picture.offset > 0xffff'ffff || !picture.memory->file().file()) return false;
    // What is asked beyond the memory is an error that ends this program. A server counts the last row whole, where openhal lets it
    // end with the picture; and the memory may be shorter than it was.
    struct stat is {};
    if (::fstat(State::descriptor(*picture.memory), &is) != 0 || picture.offset + std::uint64_t{picture.stride} * picture.height > static_cast<std::uint64_t>(is.st_size)) return false;
    const auto segment = s.segment(picture.memory);
    if (!segment) return false;
    auto& context = s.contexts[window];
    if (!context && !(context = s.context(s.display, window, 0, nullptr))) return false;
    Put put{.window = static_cast<std::uint32_t>(window), .context = static_cast<std::uint32_t>(s.number_of(context)), .all_width = static_cast<std::uint16_t>(picture.stride / 4),
            .all_height = static_cast<std::uint16_t>(picture.height), .depth = static_cast<std::uint8_t>(depth), .format = 2, .segment = segment, .offset = static_cast<std::uint32_t>(picture.offset)};
    for (std::size_t i = 0; i < changed.size(); ++i) {
        const auto& r = changed[i];
        put.from_x = static_cast<std::uint16_t>(r.x), put.from_y = static_cast<std::uint16_t>(r.y), put.width = static_cast<std::uint16_t>(r.width), put.height = static_cast<std::uint16_t>(r.height);
        put.to_x = static_cast<std::int16_t>(r.x), put.to_y = static_cast<std::int16_t>(r.y), put.says = i + 1 == changed.size();
        s.says(put, 3);
    }
    s.flush(s.connection);
    return true;
}

std::optional<unsigned long> Shares::read_by(const void* event) const {
    const auto& e = *static_cast<const Event*>(event);
    return e.type == state_->read ? std::optional(e.drawable) : std::nullopt;
}

void Shares::gone(unsigned long window) {
    if (const auto at = state_->contexts.find(window); at != state_->contexts.end()) state_->release(state_->display, at->second), state_->contexts.erase(at);
}

#else

struct Shares::State {};
std::unique_ptr<Shares> Shares::upon(void*, const Found&) { return nullptr; }
Shares::Shares(std::unique_ptr<State> state) : state_{std::move(state)} {}
Shares::~Shares() = default;
bool Shares::puts(unsigned long, unsigned, const Picture&, std::span<const Rect>) { return false; }
std::optional<unsigned long> Shares::read_by(const void*) const { return std::nullopt; }
void Shares::gone(unsigned long) {}

#endif

void leaves_the_keyboard(void* display, unsigned long window, const Found& found) {
    const auto name   = reinterpret_cast<unsigned long (*)(void*, const char*, int)>(found("XInternAtom"));
    const auto change = reinterpret_cast<int (*)(void*, unsigned long, unsigned long, unsigned long, int, int, const unsigned char*, int)>(found("XChangeProperty"));
    if (!name || !change || !display || window == 0) return;
    // When a person was last at it: 0 says that they never were, and that it is not to have the keyboard as it is mapped (EWMH).
    constexpr unsigned long kCardinal = 6, never = 0;
    change(display, window, name(display, "_NET_WM_USER_TIME", 0), kCardinal, 32, 0, reinterpret_cast<const unsigned char*>(&never), 1);
}

}  // namespace openhal::display
