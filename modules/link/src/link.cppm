// openhal.link: the connection a provider and its user have (openhal §3.5, §3.9, §3.11), for both sides of it.
//
// A message is bytes and handles, delivered whole. What is large lies in memory both sides map. Neither side believes the
// other: a message of the wrong size, a handle of another kind and a file shorter than was said are answers and no faults.
export module openhal.link;

import std;
import openhal.wire;
export import openkal.types;

export namespace openhal::link {

// An openkal handle this one owns.
class Held {
public:
    Held() = default;
    explicit Held(kal_handle handle) : handle_{handle} {}
    Held(Held&& other) noexcept : handle_{std::exchange(other.handle_, {})} {}
    Held& operator=(Held&& other) noexcept {
        std::swap(handle_, other.handle_);
        return *this;
    }
    ~Held();

    explicit operator bool() const { return handle_.h != 0; }
    kal_handle get() const { return handle_; }
    kal_handle release() { return std::exchange(handle_, {}); }
    // openkal's number of the file or the directory it is, or 0.
    std::uintptr_t file() const;
    std::uintptr_t directory() const;

private:
    kal_handle handle_ {};
};

// Memory two programs map: a file with no name. What the other side writes there it may change at any time.
class Shared {
public:
    // What such a memory's length is a multiple of here.
    static std::uint64_t unit();
    static std::expected<std::shared_ptr<Shared>, std::string> make(std::uint64_t bytes);
    // The file is not kept. `writes` is false for a side that only looks.
    static std::expected<std::shared_ptr<Shared>, std::string> map(const Held& file, std::uint64_t bytes, bool writes = true);
    // The file is kept and nothing is mapped: `read` alone tells what is in it. Who maps a file is ended by the system where the other
    // side makes it shorter, and one whom several depend upon is not to be. Memory that cannot be read so has the length it was given
    // first for good (macOS), and is mapped.
    static std::expected<std::shared_ptr<Shared>, std::string> keep(Held file, std::uint64_t bytes);
    // Neither kept nor mapped: that it is as long as was said is all that is known here.
    static std::expected<std::shared_ptr<Shared>, std::string> known(const Held& file, std::uint64_t bytes);
    ~Shared();
    Shared(const Shared&) = delete;
    Shared& operator=(const Shared&) = delete;

    std::uint64_t        size() const { return size_; }
    std::span<std::byte> bytes() const { return bytes_; }    // none where it is not mapped
    // What lies there now. False where it is not as long any more.
    bool read(std::uint64_t offset, std::span<std::byte> into) const;
    // The file of one that was made or kept here, to be sent; it stays this one's.
    const Held& file() const { return file_; }

private:
    Shared(std::span<std::byte> bytes, Held file, std::uint64_t size) : bytes_{bytes}, size_{size}, file_{std::move(file)} {}
    std::span<std::byte> bytes_;
    std::uint64_t        size_;
    Held                 file_;
};

struct Received {
    std::vector<std::byte> bytes;
    std::vector<Held>      handles;
};

// One end of a connection. Any thread sends; one receives.
class End {
public:
    static constexpr std::size_t kMostBytes = wire::kMaxMessage, kMostHandles = wire::kMostHandles;

    explicit End(std::uintptr_t connection);
    ~End();
    End(const End&) = delete;
    End& operator=(const End&) = delete;

    // The two ends of a new one.
    static std::expected<std::pair<std::shared_ptr<End>, std::shared_ptr<End>>, std::string> pair();
    // One end of a new one, and the handle of the other, which a message takes to who is to have it.
    static std::expected<std::pair<std::shared_ptr<End>, Held>, std::string> opened();
    // The one this program was started with as its input, or none.
    static std::shared_ptr<End> given();

    // False when the other side is gone. The handles stay the caller's.
    bool send(std::span<const std::byte> bytes, std::span<const Held> handles = {});
    // Waits for the next; none when the other side is gone, or `shut` was called.
    std::optional<Received> receive();
    // Whoever receives is let go, and nothing more is received.
    void shut();
    std::uintptr_t handle() const { return connection_; }

private:
    friend class Inbox;
    friend class Bell;
    std::uintptr_t    connection_;
    std::uintptr_t    waits_ { 0 };    // the queue a receive is waited for in: what is waited for there can be called off
    std::atomic<std::uintptr_t> bell_ { 0 };    // another's, where an inbox at a bell receives
    std::atomic<std::uint64_t>  asked_ { 0 };
    std::atomic<bool> shut_ { false };
    std::mutex        sending_;
};

// Nanoseconds of the clock openhal's times are told by (§3.10).
std::uint64_t now();

class Inbox;

// Where a thread waits for several things at once: for what comes by the connections of its inboxes, and for whoever rings.
// One thread waits at it and reads there, in the place of one for each connection; any thread rings. Who rings may hold it
// for longer than anybody waits: it is rung for nobody then. Who has waited takes all that his inboxes have, until `next` gives none,
// before he waits again: for what he left there nobody rings a second time.
class Bell {
public:
    Bell();
    ~Bell();
    Bell(const Bell&) = delete;
    Bell& operator=(const Bell&) = delete;

    // One that comes between two waits ends the next at once, and many are one.
    void ring();
    // Until it is rung, until something came by one of its connections or one ended, or until `due`, by the clock of `now`.
    void wait(std::optional<std::uint64_t> due = {});

private:
    friend class Inbox;
    struct Receiving;
    // What the queue has by then, each to whom it is for. Whether there is more than `by`, who asks for himself, is told by what he is given:
    // a ring, what came by another connection, the end of his own. That ends the next wait at the bell, or nobody would know of it.
    bool takes(std::uint64_t most, const Inbox* by = nullptr);
    std::uintptr_t                          queue_ { 0 };
    bool                                    owes_ { false };    // something has come that nobody has waited for
    std::atomic<bool>                       rung_ { false };
    std::vector<std::shared_ptr<Receiving>> asked_;    // what the queue has not given back yet: whoever asked may be gone before
};

// How one hears that something has come: by a call from a thread that reads for him, or at the bell where he waits, who then
// reads it himself.
class Woken {
public:
    Woken() = default;
    Woken(std::shared_ptr<Bell> at) : at_{std::move(at)} {}
    template <class F> requires std::invocable<F&> && std::constructible_from<std::function<void()>, F>
    Woken(F call) : call_{std::move(call)} {}
    const std::shared_ptr<Bell>& at() const { return at_; }
    explicit operator bool() const { return at_ || call_; }
    // Tells it, from any thread.
    void operator()() const {
        if (at_) at_->ring();
        else if (call_) call_();
    }

private:
    std::shared_ptr<Bell> at_;
    std::function<void()> call_;
};

// What a connection says, and that it has ended, so that one who waits for several things waits for all of them. Without a bell it
// is gathered on a thread of its own, which calls `woken` after each. With one, whoever waits there reads, and it is made, asked and
// let go on that thread alone. `seen` is given each before anybody can take it, on the thread that reads: with a bell that is the
// one who waits, so what must be seen while he is busy is not seen there.
class Inbox {
public:
    Inbox(std::shared_ptr<End> end, Woken woken = {}, std::function<void(const Received&)> seen = {});
    ~Inbox();    // lets the connection go
    Inbox(const Inbox&) = delete;
    Inbox& operator=(const Inbox&) = delete;

    // The next that has come; none when there is none now.
    std::optional<Received> next();
    // Waits for one, at most so long; none when the time has passed or the other side is gone.
    std::optional<Received> wait(std::chrono::nanoseconds most);
    // Nothing is left and nothing more comes.
    bool over() const;
    // Nothing more comes; what did may not have been taken.
    bool ended() const;

private:
    friend class Bell;
    void asks();    // the bell's queue for the next
    void came(std::optional<Received> received);

    // What one side may have waiting that nobody has taken: a side that says more is read no further until some is.
    static constexpr std::size_t kMost = 4096;

    std::shared_ptr<End>        end_;
    Woken                       woken_;
    std::function<void(const Received&)> seen_;
    mutable std::mutex          mutex_;
    std::condition_variable     changed_;
    std::deque<Received>        come_;
    bool                        over_ { false }, leaving_ { false };
    std::shared_ptr<Bell::Receiving> receiving_;
    std::jthread                reads_;
};

// A provider that was started ends with whoever holds this: the connection goes first, by which it knows, and one that does
// not go by itself is ended.
struct Provider {
    std::shared_ptr<End>  end;
    std::shared_ptr<void> program;
    ~Provider() { end.reset(), program.reset(); }
};

// The program `name` in the first of these directories that has it: a file of that name, or with the ending of a program for Windows
// or of an image. A system's own search knows no image where it knows programs by their endings. Empty where none has it.
std::filesystem::path program_in(std::span<const std::filesystem::path> directories, std::string_view name);
// The provider the variable names, or the program `name` beside this one, beside the loader of images that runs this one, or on
// PATH, started with a connection as its input and `words`; or, where the variable says `local:<path>`, whoever listens there (openhal §3.5). `named`, where it says
// anything, is what the variable would.
std::expected<Provider, std::string> reach(std::string_view variable, std::string_view name, std::span<const std::string> words = {}, std::string named = {});
// One of a connection's ends at the path `at`; the error says that nobody is there.
std::expected<std::shared_ptr<End>, std::string> meet(std::string_view at);
// The same of bytes that flow, for whoever listens there with words of another kind: a connection of openkal's, the caller's.
std::expected<Held, std::string> dial(std::string_view at);

}  // namespace openhal::link

module :private;

import mcpplibs.os.channel;
import mcpplibs.os.env;
import mcpplibs.os.process;
import openkal.conn;
import openkal.event;
import openkal.fs;
import openkal.map;
import openkal.memory;
import openkal.stream;

namespace openhal::link {

namespace os = mcpplibs::os;

constexpr std::uint32_t kQueue = 11;    // KAL_KIND_EVENT, which openkal's modules name from 0.27.6 on

Held::~Held() { if (handle_.h) kal_close(handle_); }
std::uintptr_t Held::file() const { return handle_.kind == kal::kind::file ? handle_.h : 0; }
std::uintptr_t Held::directory() const { return handle_.kind == kal::kind::dir ? handle_.h : 0; }

std::uint64_t Shared::unit() { return std::max<std::uint64_t>(kal_memory_granularity(), 4096); }

namespace {
bool as_long_as(kal_file file, std::uint64_t bytes) {
    kal_node_info info{};
    info.self_size = sizeof info;
    return file.h && bytes != 0 && kal_fs_file_info(file, kal::fs::field::size, &info) == kal_ok && info.size >= bytes;
}
constexpr std::string_view kShorter = "the memory file is shorter than was said";

bool can_be_read(kal_file file) {
    std::byte one{};
    return kal_fs_read_at(file, &one, 1, 0) == 1;
}
constexpr auto kAnonymous = (kal::fs::open::anonymous | kal::fs::open::read | kal::fs::open::write).bits;
// Whether this system's memory without a name can be read as a file is. It is asked of memory of one's own: another's may be made to fail.
bool memory_can_be_read() {
    static const bool can = [] {
        kal_file file{};
        if (kal_fs_open(kal_dir{}, nullptr, 0, kAnonymous, &file) != kal_ok) return true;
        const Held held{kal_handle{kal::kind::file, file.h}};
        return kal_fs_truncate(file, Shared::unit()) != kal_ok || can_be_read(file);
    }();
    return can;
}
}  // namespace

std::expected<std::shared_ptr<Shared>, std::string> Shared::keep(Held held, std::uint64_t bytes) {
    const kal_file file{held.file()};
    if (!as_long_as(file, bytes)) return std::unexpected(std::string(kShorter));
    if (can_be_read(file)) return std::shared_ptr<Shared>(new Shared({}, std::move(held), bytes));
    if (memory_can_be_read()) return std::unexpected("the memory file cannot be read");
    auto mapped = map(held, bytes, false);
    if (mapped) (*mapped)->file_ = std::move(held);
    return mapped;
}

std::expected<std::shared_ptr<Shared>, std::string> Shared::known(const Held& held, std::uint64_t bytes) {
    if (!as_long_as(kal_file{held.file()}, bytes)) return std::unexpected(std::string(kShorter));
    return std::shared_ptr<Shared>(new Shared({}, {}, bytes));
}

bool Shared::read(std::uint64_t offset, std::span<std::byte> into) const {
    if (offset > size_ || into.size() > size_ - offset) return false;
    if (!bytes_.empty()) return std::ranges::copy(bytes_.subspan(static_cast<std::size_t>(offset), into.size()), into.begin()), true;
    while (!into.empty()) {
        const auto n = kal_fs_read_at(kal_file{file_.file()}, into.data(), into.size(), offset);
        if (n <= 0) return false;
        offset += static_cast<std::uint64_t>(n);
        into = into.subspan(static_cast<std::size_t>(n));
    }
    return true;
}

std::expected<std::shared_ptr<Shared>, std::string> Shared::map(const Held& held, std::uint64_t bytes, bool writes) {
    void* region = nullptr;
    const kal_file file{held.file()};
    if (!as_long_as(file, bytes)) return std::unexpected(std::string(kShorter));
    const auto how = writes ? kal::map::write | kal::map::shared : kal::map::shared;
    if (kal_map_file(file, 0, static_cast<kal_uintptr>(bytes), how.bits, &region) != kal_ok) return std::unexpected("the memory file cannot be mapped");
    return std::shared_ptr<Shared>(new Shared({static_cast<std::byte*>(region), static_cast<std::size_t>(bytes)}, {}, bytes));
}

std::expected<std::shared_ptr<Shared>, std::string> Shared::make(std::uint64_t bytes) {
    kal_file   file{};
    if (kal_fs_open(kal_dir{}, nullptr, 0, kAnonymous, &file) != kal_ok) return std::unexpected("no memory file can be made");
    Held held{kal_handle{kal::kind::file, file.h}};
    if (kal_fs_truncate(file, bytes) != kal_ok) return std::unexpected("the memory file cannot be so long");
    auto mapped = map(held, bytes);
    if (mapped) (*mapped)->file_ = std::move(held);
    return mapped;
}

Shared::~Shared() { if (!bytes_.empty()) kal_map_release(bytes_.data(), bytes_.size()); }

End::End(std::uintptr_t connection) : connection_{connection} {
    if (kal_event made{}; kal_event_open(&made) == kal_ok) waits_ = made.h;
}

End::~End() {
    kal_close(kal_handle{kQueue, waits_});
    kal_close(kal_handle{kal::kind::conn, connection_});
}

std::expected<std::pair<std::shared_ptr<End>, Held>, std::string> End::opened() {
    kal_conn a{}, b{};
    if (kal_conn_pair(kal::conn::messages_with_handles.bits, &a, &b) != kal_ok) return std::unexpected("no connection can be made");
    return std::pair{std::make_shared<End>(a.h), Held{kal_handle{kal::kind::conn, b.h}}};
}

std::expected<std::pair<std::shared_ptr<End>, std::shared_ptr<End>>, std::string> End::pair() {
    return opened().transform([](auto made) { return std::pair{std::move(made.first), std::make_shared<End>(made.second.release().h)}; });
}

std::shared_ptr<End> End::given() {
    kal_conn made{};
    return kal_conn_adopt(kal_stdin(), kal::conn::messages_with_handles.bits, &made) == kal_ok ? std::make_shared<End>(made.h) : nullptr;
}

bool End::send(std::span<const std::byte> bytes, std::span<const Held> handles) {
    std::array<kal_handle, kMostHandles> plain;
    if (handles.size() > plain.size()) return false;
    std::ranges::transform(handles, plain.begin(), &Held::get);
    const kal_message out{sizeof(kal_message), const_cast<std::byte*>(bytes.data()), bytes.size(), plain.data(), handles.size()};
    kal_uintptr       sent = 0;
    const std::lock_guard held(sending_);
    return kal_conn_send(kal_conn{connection_}, &out, &sent) == kal_ok;
}

constexpr std::uint64_t kReceive = 1;    // the one operation of an end's queue

std::optional<Received> End::receive() {
    std::array<std::byte, kMostBytes>    bytes;
    std::array<kal_handle, kMostHandles> handles{};
    kal_message in{sizeof(kal_message), bytes.data(), bytes.size(), handles.data(), handles.size()};
    if (kal_event_recv(kal_event{waits_}, kal_conn{connection_}, &in, kReceive) != kal_ok) return std::nullopt;
    if (shut_) kal_event_cancel(kal_event{waits_}, kReceive);
    kal_completion done{.size = sizeof(kal_completion)};
    if (kal_event_wait(kal_event{waits_}, &done, 1, ~std::uint64_t{0}) != 1 || done.result < 0 || (done.result == 0 && done.count == 0)) return std::nullopt;
    Received r{{bytes.begin(), bytes.begin() + done.result}, {}};
    for (std::size_t i = 0; i < done.count; ++i) r.handles.emplace_back(handles[i]);
    return r;
}

// The other side is told where a system can end a connection that is held still; where it cannot, it is told by its release.
void End::shut() {
    shut_ = true;
    if (const auto bell = bell_.load()) kal_event_cancel(kal_event{bell}, asked_);
    else kal_event_cancel(kal_event{waits_}, kReceive);
    kal_conn_shutdown(kal_conn{connection_}, static_cast<int>(kal::conn::shut::both));
}

std::uint64_t now() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// One receive a queue was asked for. What it is written to is the queue's until that gives it back, whoever is gone by then.
struct Bell::Receiving {
    Inbox*                                    of { nullptr };    // none any more where it was let go
    std::array<std::byte, End::kMostBytes>    bytes;
    std::array<kal_handle, End::kMostHandles> handles{};
    kal_message                               into{};
    std::uint64_t tag() const { return reinterpret_cast<std::uintptr_t>(this); }
};

Bell::Bell() {
    if (kal_event made{}; kal_event_open(&made) == kal_ok) queue_ = made.h;
}
Bell::~Bell() { kal_close(kal_handle{kQueue, queue_}); }    // which gives back what it has, and after that the room for it goes

void Bell::ring() {
    if (!rung_.exchange(true) && kal_event_post(kal_event{queue_}, 0) != kal_ok) rung_ = false;    // or no later one would be tried
}

void Bell::wait(std::optional<std::uint64_t> due) {
    const auto at = due ? now() : 0;
    (void)takes(std::exchange(owes_, false) ? 0 : due ? *due - std::min(at, *due) : ~std::uint64_t{0});
}

bool Bell::takes(std::uint64_t most, const Inbox* by) {
    std::array<kal_completion, 8> done;
    for (auto& each : done) each = {.size = sizeof(kal_completion)};
    bool       others = false;
    const auto count  = kal_event_wait(kal_event{queue_}, done.data(), done.size(), most);
    if (count < 0) std::this_thread::sleep_for(std::chrono::nanoseconds{std::min<std::uint64_t>(most, 10'000'000)});    // there is no queue: who waits looks by himself
    for (const auto& each : std::span(done).first(static_cast<std::size_t>(std::max<kal_intptr>(count, 0)))) {
        if (each.tag == 0) {
            rung_.exchange(false), others = true;    // before who waits looks: a ring after this is another, and what came with one before is seen
            continue;
        }
        const auto asked = std::ranges::find(asked_, each.tag, &Receiving::tag);
        if (asked == asked_.end()) continue;
        const auto given = std::move(*asked);
        asked_.erase(asked);
        std::optional<Received> received;
        if (each.result > 0 || (each.result == 0 && each.count != 0)) {
            received.emplace(std::vector(given->bytes.begin(), given->bytes.begin() + each.result));
            for (const auto& handle : std::span(given->handles).first(each.count)) received->handles.emplace_back(handle);
        }
        if (given->of) others = others || given->of != by || !received, given->of->came(std::move(received));
    }
    return others;
}

void Inbox::asks() {
    auto& bell = *woken_.at();
    receiving_->into = {sizeof(kal_message), receiving_->bytes.data(), receiving_->bytes.size(), receiving_->handles.data(), receiving_->handles.size()};
    if (kal_event_recv(kal_event{bell.queue_}, kal_conn{end_->connection_}, &receiving_->into, receiving_->tag()) != kal_ok) {
        over_ = true;
        return bell.ring();    // nothing else would end the wait for it
    }
    bell.asked_.push_back(receiving_);
    if (end_->shut_) kal_event_cancel(kal_event{bell.queue_}, receiving_->tag());
}

void Inbox::came(std::optional<Received> received) {
    if (!received) return void(over_ = true);
    if (seen_) seen_(*received);
    come_.push_back(std::move(*received));
    if (come_.size() < kMost) asks();
}

Inbox::Inbox(std::shared_ptr<End> end, Woken woken, std::function<void(const Received&)> seen)
    : end_{std::move(end)}, woken_{std::move(woken)}, seen_{std::move(seen)} {
    if (const auto& bell = woken_.at()) {
        receiving_     = std::make_shared<Bell::Receiving>();
        receiving_->of = this;
        end_->asked_ = receiving_->tag(), end_->bell_ = bell->queue_;
        asks();
        return;
    }
    reads_ = std::jthread{[this] {
        for (;;) {
            auto received = end_->receive();
            if (received && seen_) seen_(*received);
            {
                std::unique_lock held{mutex_};
                changed_.wait(held, [&] { return come_.size() < kMost || leaving_; });
                if (received && !leaving_) come_.push_back(std::move(*received));
                else over_ = true;
            }
            changed_.notify_all();
            woken_();
            const std::lock_guard held{mutex_};
            if (over_) return;
        }
    }};
}

Inbox::~Inbox() {
    if (receiving_) {
        receiving_->of = nullptr;
        end_->shut();
        end_->bell_ = 0;
        return;
    }
    {
        const std::lock_guard held{mutex_};
        leaving_ = true;
    }
    changed_.notify_all();
    end_->shut();
}

std::optional<Received> Inbox::next() { return wait(std::chrono::nanoseconds{0}); }

std::optional<Received> Inbox::wait(std::chrono::nanoseconds most) {
    std::optional<Received> first;
    if (const auto& bell = woken_.at()) {
        const auto due = now() + static_cast<std::uint64_t>(std::max<std::int64_t>(most.count(), 0));
        for (auto at = now(); come_.empty() && !over_; at = now()) {
            if (bell->takes(due - std::min(at, due), this)) bell->owes_ = true;
            if (at >= due) break;
        }
        if (come_.empty()) return first;
        first = std::move(come_.front());
        come_.pop_front();
        if (come_.size() == kMost - 1 && !over_) asks();
        return first;
    }
    {
        std::unique_lock held{mutex_};
        const auto any = [&] { return !come_.empty() || over_; };
        if (most.count() > 0) changed_.wait_for(held, most, any);
        if (come_.empty()) return std::nullopt;
        first = std::move(come_.front());
        come_.pop_front();
    }
    changed_.notify_all();
    return first;
}

bool Inbox::over() const {
    const std::lock_guard held{mutex_};
    return over_ && come_.empty();
}
bool Inbox::ended() const {
    const std::lock_guard held{mutex_};
    return over_;
}

namespace {

std::expected<kal_conn, std::string> connects(std::string_view path, std::uint32_t how) {
    const auto nobody = [&] { return std::unexpected(std::format("nobody listens at `{}`", path)); };
    const auto cut = path.find_last_of("/\\");
    if (cut == path.npos) return nobody();
    const auto name = path.substr(cut + 1);
    const auto at   = kal::fs::locate(path.data(), cut + 1);
    const auto rest = at.rest > cut ? std::string_view{"."} : path.substr(at.rest, cut - at.rest);
    kal_dir    in{};
    if (at.base.h == 0 || kal_fs_open_dir(at.base, rest.data(), rest.size(), &in) != kal_ok) return nobody();
    const auto place = kal::conn::at(in, name.data(), name.size());
    kal_conn   made{};
    const int  met = kal_conn_open(how, &place, &made);
    kal::fs::close(in);
    if (met != kal_ok) return nobody();
    return made;
}

}  // namespace

std::expected<std::shared_ptr<End>, std::string> meet(std::string_view path) {
    return connects(path, kal::conn::messages_with_handles.bits).transform([](kal_conn c) { return std::make_shared<End>(c.h); });
}

std::expected<Held, std::string> dial(std::string_view path) {
    return connects(path, 0).transform([](kal_conn c) { return Held{kal_handle{kal::kind::conn, c.h}}; });
}

std::filesystem::path program_in(std::span<const std::filesystem::path> directories, std::string_view name) {
    std::error_code ignored;
    for (const auto& directory : directories)
        for (const std::string_view ending : {"", ".exe", ".oke"})
            if (auto file = directory / std::format("{}{}", name, ending); std::filesystem::is_regular_file(file, ignored)) return file;
    return {};
}

std::expected<Provider, std::string> reach(std::string_view variable, std::string_view name, std::span<const std::string> words, std::string named) {
    constexpr std::string_view kAtAName = "local:";
    if (named.empty())
        if (const auto* said = std::getenv(std::string(variable).c_str())) named = said;
    if (named.starts_with(kAtAName))
        return meet(std::string_view{named}.substr(kAtAName.size())).transform([](auto end) { return Provider{std::move(end), nullptr}; });
    std::filesystem::path program = named;
    if (program.empty()) {
        std::vector<std::filesystem::path> directories;
        if (const auto image = os::env::image()) directories.push_back(image->parent_path());
        if (const auto loader = os::env::loader()) directories.push_back(loader->parent_path());
        directories.append_range(os::env::search_path());
        program = program_in(directories, name);
    }
    if (program.empty()) return std::unexpected(std::format("{} is neither beside this program nor on PATH", name));
    kal_conn mine{}, theirs{};
    if (kal_conn_pair(kal::conn::messages_with_handles.bits, &mine, &theirs) != kal_ok) return std::unexpected("no connection can be made");
    auto end   = std::make_shared<End>(mine.h);
    auto given = os::channel::endpoint::adopt(theirs.h);
    os::process::spawn_options options;
    options.program        = program;
    options.args.assign(words.begin(), words.end());
    options.input_channel  = &given;
    options.out            = os::process::stdio::null;
    options.err            = os::process::stdio::inherit;
    options.bound_lifetime = true;
    auto started = os::process::process::spawn(options);
    given.close();
    if (!started) return std::unexpected(std::format("`{}` cannot be started: {}", program.string(), started.error().message()));
    const auto lets_go = [](os::process::process* program) {
        program->wait_for(std::chrono::seconds{1});
        delete program;
    };
    return Provider{std::move(end), std::shared_ptr<os::process::process>(new os::process::process(std::move(*started)), lets_go)};
}

}  // namespace openhal::link
