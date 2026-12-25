// openhal.virtio.render: a graphics card as virtio-gpu with contexts and memory of the host's, and without a screen (virtio 1.2
// §5.7; openhal 0.6 §9.20). A guest's program has a context, and a context a conversation with a provider of graphics cards
// (openhal §11), which the program's own driver writes Vulkan's commands to: they are carried here and not looked at.
export module openhal.virtio.render;

import std;
import openhal.machine;
import openhal.gpu;
import openhal.virtio;

export namespace openhal::virtio {

// A file of openkal's, closed with its last holder.
using File = std::shared_ptr<const std::uintptr_t>;

// A conversation with a provider of graphics cards, which ends with this.
class Conversation {
public:
    virtual ~Conversation() = default;
    // One message after another; `file` goes with it, and is borrowed. What is said when the provider has gone is dropped.
    virtual void say(const gpu::Message& message, std::uintptr_t file = 0) = 0;
};

// What the device is served by. All of it is called from a thread of the device's.
struct Cards {
    // Given what the provider says, one message after another, from another thread; nothing when it has gone, and then no more.
    using Heard = std::function<void(std::optional<gpu::Message> message, File file)>;

    gpu::Takes                                                takes;     // what a provider says here that it takes
    std::function<std::unique_ptr<Conversation>(Heard heard)> meet;      // begins a conversation; none where that cannot be
    std::function<File(std::uint64_t bytes)>                  memory;    // a new file of so many bytes, zero; none likewise
};

class Render final : public Submitting {
public:
    // The contexts and the resources the device holds for a guest; the bytes of its resources are no more than its addresses.
    static constexpr std::size_t kContexts = 64, kResources = 1u << 16;

    // `addresses` is how many bytes of memory the guest can have mapped at a time.
    Render(Cards cards, std::uint64_t addresses);
    ~Render() override;

private:
    class Command;
    class Server;
    std::shared_ptr<Request> prepare(std::uint32_t queue, const Chain& chain) override;
    void                     reset() override;
    void                     placing(const machine::Window& window) override;
    void                     gone() override;

    std::unique_ptr<Server> server_;
};

}  // namespace openhal::virtio

module :private;

namespace openhal::virtio {

namespace {

constexpr std::uint64_t kVirgl = 1ull << 0, kBlob = 1ull << 3, kContextInit = 1ull << 4;
constexpr std::uint8_t  kHostVisible = 1;    // the shared memory region of what the guest maps
constexpr std::uint64_t kPage = 4096;
constexpr std::size_t   kHeader = 24;
constexpr std::uint32_t kFenced = 1, kOfTimeline = 2;    // of a command's flags
constexpr std::uint32_t kVenus = 4;                      // the capability set
constexpr std::uint32_t kOfHost = 2;                     // a resource's memory
constexpr std::uint32_t kCached = 1;                     // how the guest maps it

// Commands and responses.
constexpr std::uint32_t kUnref = 0x102, kSetInfo = 0x108, kSet = 0x109, kCreateBlob = 0x10c, kCreateContext = 0x200, kDestroyContext = 0x201,
                        kAttach = 0x202, kDetach = 0x203, kSubmit = 0x207, kMap = 0x208, kUnmap = 0x209;
constexpr std::uint32_t kDone = 0x1100, kDoneSetInfo = 0x1102, kDoneSet = 0x1103, kDoneMap = 0x1106, kUnspecified = 0x1200, kNoMemory = 0x1201,
                        kNoResource = 0x1203, kNoContext = 0x1204, kWrong = 0x1205;

std::uint64_t le(std::span<const std::byte> b, std::size_t at, std::size_t size) {
    std::uint64_t v = 0;
    for (std::size_t i = size; i > 0; --i) v = v << 8 | std::to_integer<std::uint64_t>(b[at + i - 1]);
    return v;
}
std::uint32_t le32(std::span<const std::byte> b, std::size_t at) { return static_cast<std::uint32_t>(le(b, at, 4)); }
void add(std::vector<std::byte>& out, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) out.push_back(static_cast<std::byte>(value >> (8 * i)));
}

// The capability set `venus`: which commands the provider takes. Its versions of the two extensions that write them down are
// those of the format's version 1.
std::vector<std::byte> capabilities(const gpu::Takes& takes) {
    std::array<std::uint32_t, 32> extensions{1};    // the first bit says that the others mean something
    for (const auto number : takes.extensions)
        if (number / 32 < extensions.size()) extensions[number / 32] |= 1u << number % 32;
    std::vector<std::byte> set;
    for (const std::uint32_t v : {takes.format, takes.registry, 1u, 4u, 1u}) add(set, v, 4);    // memory without an object is given
    for (const auto word : extensions) add(set, word, 4);
    for (const std::uint32_t v : {1u, 1u, 0u}) add(set, v, 4);    // waiting is the user's; queues have timelines; memory comes from here
    return set;
}

}  // namespace

// ── one command ─────────────────────────────────────────────────────

class Render::Command final : public Render::Request {
public:
    static constexpr std::size_t kMost = kHeader + 8 + wire::kMaxMessage;

    explicit Command(Server& server, std::size_t size) : asked(size), server_(server) {}
    std::size_t   bytes() const override { return asked.size() + kHeader; }
    void          submit(std::function<void(std::size_t)> done) override;
    std::uint32_t deliver(const Chain& chain, std::size_t) override { return static_cast<std::uint32_t>(scatter(chain, 0, response)); }

    std::uint32_t              type() const { return asked.size() < kHeader ? 0 : le32(asked, 0); }
    bool                       fenced() const { return asked.size() >= kHeader && (le32(asked, 4) & kFenced); }
    std::uint32_t              context() const { return le32(asked, 16); }
    std::uint32_t              timeline() const { return le32(asked, 4) & kOfTimeline ? static_cast<std::uint32_t>(le(asked, 20, 1)) : 0; }
    std::span<const std::byte> rest() const { return std::span<const std::byte>(asked).subspan(std::min(kHeader, asked.size())); }

    void respond(std::uint32_t with, std::span<const std::byte> body) {
        // The fence it asked for is signalled by its response.
        add(response, with, 4);
        add(response, fenced() ? le32(asked, 4) & (kFenced | kOfTimeline) : 0, 4);
        add(response, fenced() ? le(asked, 8, 8) : 0, 8);
        add(response, asked.size() < kHeader ? 0 : le(asked, 16, 8), 8);
        response.append_range(body);
    }

    std::vector<std::byte> asked, response;

private:
    Server& server_;
};

// ── who carries them out ────────────────────────────────────────────

// All of it is done by one thread, one command after another: what a command waits for, a provider's answer or the machine's,
// comes to the same place the commands do, and nobody who brings something is held.
class Render::Server {
public:
    using Done = std::function<void(std::size_t)>;

    Server(Cards cards, std::uint64_t addresses)
        : cards_(std::move(cards)), addresses_(addresses), capabilities_(capabilities(cards_.takes)), mail_(std::make_shared<Mail>()),
          thread_([this] { serve(); }) {}
    ~Server() {
        mail_->close();
        thread_.join();
    }

    void take(Command& command, Done done) { mail_->put(Asked{&command, std::move(done)}); }
    void reset() { mail_->put(Reset{}); }
    void window(std::optional<machine::Window> window) {
        const std::lock_guard lock(window_mutex_);
        window_ = std::move(window);
    }

private:
    struct Asked {
        Command* command;    // which `done` keeps
        Done     done;
    };
    struct Told {
        std::uint64_t               meeting;    // the conversation's number: a context's may come again
        std::optional<gpu::Message> message;
        File                        file;
    };
    struct Placed {
        std::uint64_t asked;
        bool          done;
    };
    struct Reset {};
    using Event = std::variant<Asked, Told, Placed, Reset>;

    struct Mail {
        std::mutex              mutex;
        std::condition_variable came;
        std::deque<Event>       events;
        bool                    open { true };

        void put(Event event) {
            const std::lock_guard lock(mutex);
            if (!open) return;
            events.push_back(std::move(event));
            came.notify_one();
        }
        void close() {
            const std::lock_guard lock(mutex);
            open = false;
            came.notify_one();
        }
        std::optional<Event> next() {
            std::unique_lock lock(mutex);
            came.wait(lock, [&] { return !open || !events.empty(); });
            if (!open) return std::nullopt;
            auto first = std::move(events.front());
            events.pop_front();
            return first;
        }
    };

    struct Context {
        std::uint64_t                   meeting { 0 };
        std::unique_ptr<Conversation>   with;    // none once it has ended
        std::map<std::uint64_t, Asked>  fences;
    };
    struct Resource {
        File                         file;
        std::uint64_t                bytes { 0 };
        std::set<std::uint32_t>      contexts;    // whose providers have it by its number
        std::optional<std::uint64_t> at;          // where the guest sees it
    };
    // What the command in front waits for, and what is done then.
    struct Lending { std::uint32_t context, id; std::uint64_t bytes; };
    struct Giving { std::uint32_t context; std::uint64_t fence; };
    struct Moving { std::uint64_t asked; std::function<std::uint32_t(bool done)> then; };

    void serve() {
        while (auto event = mail_->next()) {
            if (auto* asked = std::get_if<Asked>(&*event)) waiting_.push_back(std::move(*asked));
            else if (auto* told = std::get_if<Told>(&*event)) heard(*told);
            else if (const auto* placed = std::get_if<Placed>(&*event)) moved(*placed);
            else over();
            while (!lending_ && !giving_ && !moving_ && !waiting_.empty()) {
                front_ = std::move(waiting_.front());
                waiting_.pop_front();
                carry_out();
            }
        }
    }

    // Answers the command in front.
    void answer(std::uint32_t with, std::span<const std::byte> body = {}) {
        const auto asked = std::move(front_);
        front_ = {};
        asked.command->respond(with, body);
        asked.done(0);
    }

    void carry_out() {
        const auto& command = *front_.command;
        const auto  rest    = command.rest();
        const auto  needs   = [&](std::size_t bytes) { return rest.size() >= bytes; };
        switch (command.type()) {
            case kSetInfo:
                if (!needs(4) || le32(rest, 0) != 0) return answer(kWrong);
                {
                    std::vector<std::byte> body;
                    for (const std::uint32_t v : {kVenus, 0u, static_cast<std::uint32_t>(capabilities_.size()), 0u}) add(body, v, 4);
                    return answer(kDoneSetInfo, body);
                }
            case kSet:            return needs(8) && le32(rest, 0) == kVenus ? answer(kDoneSet, capabilities_) : answer(kWrong);
            case kCreateContext:  return answer(needs(8) && (le32(rest, 4) & 0xff) == kVenus ? create(command.context()) : kWrong);
            case kDestroyContext: return answer(destroy(command.context()));
            case kAttach:         return needs(4) ? attach(command.context(), le32(rest, 0)) : answer(kWrong);
            case kDetach:         return answer(needs(4) ? detach(command.context(), le32(rest, 0)) : kWrong);
            case kSubmit:         return submit(rest);
            case kCreateBlob:     return needs(32) ? make(rest) : answer(kWrong);
            case kMap:            return needs(16) ? map(le32(rest, 0), le(rest, 8, 8)) : answer(kWrong);
            case kUnmap:          return needs(4) ? unmap(le32(rest, 0), kDone, false) : answer(kWrong);
            case kUnref:          return needs(4) ? unmap(le32(rest, 0), kDone, true) : answer(kWrong);
            default:              return answer(kWrong);
        }
    }

    // ── contexts ──

    std::uint32_t create(std::uint32_t id) {
        if (!id || contexts_.contains(id)) return kNoContext;
        if (contexts_.size() >= kContexts) return kNoMemory;
        const auto meeting = ++meetings_;
        auto       with    = cards_.meet([mail = mail_, meeting](std::optional<gpu::Message> message, File file) {
            mail->put(Told{meeting, std::move(message), std::move(file)});
        });
        if (!with) return kUnspecified;
        contexts_.emplace(id, Context{meeting, std::move(with), {}});
        return kDone;
    }

    std::uint32_t destroy(std::uint32_t id) {
        const auto at = contexts_.find(id);
        if (at == contexts_.end()) return kNoContext;
        end(at->second);
        contexts_.erase(at);
        for (auto& [number, resource] : resources_) resource.contexts.erase(id);
        return kDone;
    }

    // Nothing more comes of its conversation: whoever waits for a fence is told so.
    void end(Context& context) {
        context.with.reset();
        for (auto& [number, asked] : std::exchange(context.fences, {})) {
            asked.command->respond(kUnspecified, {});
            asked.done(0);
        }
    }

    void submit(std::span<const std::byte> rest) {
        const auto at = contexts_.find(front_.command->context());
        if (at == contexts_.end()) return answer(kNoContext);
        if (rest.size() < 8 || le32(rest, 0) > rest.size() - 8) return answer(kWrong);
        auto& context = at->second;
        if (!context.with) return answer(kUnspecified);
        if (const auto commands = rest.subspan(8, le32(rest, 0)); !commands.empty()) {
            const gpu::Message message = gpu::Commands{{commands.begin(), commands.end()}};
            if (gpu::encode(message).size() > wire::kMaxMessage) return answer(kNoMemory);    // they lie in memory the program shares
            context.with->say(message);
        }
        if (!front_.command->fenced()) return answer(kDone);
        const auto number = ++fences_;
        const auto timeline = front_.command->timeline();
        context.fences.emplace(number, std::move(front_));
        front_ = {};
        context.with->say(gpu::Fence{timeline, number});
    }

    // ── resources ──

    void attach(std::uint32_t id, std::uint32_t number) {
        const auto context  = contexts_.find(id);
        const auto resource = resources_.find(number);
        if (context == contexts_.end()) return answer(kNoContext);
        if (resource == resources_.end()) return answer(kNoResource);
        give(*context, number, resource->second);
    }
    // Answers when the context's provider has the memory: the guest's program then names it in a ring, which has no order with
    // what is said here.
    void give(std::pair<const std::uint32_t, Context>& to, std::uint32_t number, Resource& resource) {
        if (!to.second.with || !resource.contexts.insert(to.first).second) return answer(kDone);
        giving_ = Giving{to.first, ++fences_};
        to.second.with->say(provider::Memory{number, resource.bytes}, *resource.file);
        to.second.with->say(gpu::Fence{0, giving_->fence});
    }

    std::uint32_t detach(std::uint32_t id, std::uint32_t number) {
        const auto context  = contexts_.find(id);
        const auto resource = resources_.find(number);
        if (context == contexts_.end()) return kNoContext;
        if (resource == resources_.end()) return kNoResource;
        if (resource->second.contexts.erase(id) && context->second.with) context->second.with->say(provider::Forget{number});
        return kDone;
    }

    void make(std::span<const std::byte> rest) {
        const auto id = le32(rest, 0), of = le32(rest, 4);
        const auto object = le(rest, 16, 8), bytes = le(rest, 24, 8);
        if (!id || resources_.contains(id)) return answer(kNoResource);
        if (of != kOfHost || le32(rest, 12) || !bytes || bytes % kPage) return answer(kWrong);
        if (resources_.size() >= kResources || bytes > addresses_ - held_) return answer(kNoMemory);
        const auto context = contexts_.find(front_.command->context());
        if (!object) {
            auto file = cards_.memory(bytes);
            if (!file) return answer(kNoMemory);
            // Whose program made it names it before a kernel attaches it.
            auto& made = keep(id, {std::move(file), bytes, {}, {}});
            return context == contexts_.end() ? answer(kDone) : give(*context, id, made);
        }
        if (context == contexts_.end()) return answer(kNoContext);
        if (!context->second.with) return answer(kUnspecified);
        lending_ = Lending{context->first, id, bytes};
        context->second.with->say(gpu::Lend{object, id});
    }
    Resource& keep(std::uint32_t id, Resource resource) {
        held_ += resource.bytes;
        return resources_.emplace(id, std::move(resource)).first->second;
    }

    void map(std::uint32_t id, std::uint64_t offset) {
        const auto at = resources_.find(id);
        if (at == resources_.end()) return answer(kNoResource);
        auto& resource = at->second;
        if (resource.at || offset % kPage || offset > addresses_ || resource.bytes > addresses_ - offset) return answer(kWrong);
        move([&](const machine::Window& window, auto done) { window.place(window.address + offset, *resource.file, resource.bytes, std::move(done)); },
             [this, id, offset](bool done) {
                 if (done) resources_.at(id).at = offset;
                 return done ? kDoneMap : kWrong;
             });
    }

    // Takes a resource out of the guest's sight, and ends it where `last`.
    void unmap(std::uint32_t id, std::uint32_t with, bool last) {
        const auto at = resources_.find(id);
        if (at == resources_.end()) return answer(kNoResource);
        const auto then = [this, id, with, last](bool done) {
            const auto resource = resources_.find(id);
            resource->second.at.reset();
            if (last) {
                for (const auto context : resource->second.contexts)
                    if (const auto c = contexts_.find(context); c != contexts_.end() && c->second.with) c->second.with->say(provider::Forget{id});
                held_ -= resource->second.bytes;
                resources_.erase(resource);
            }
            return done ? with : kUnspecified;
        };
        if (!at->second.at) return answer(last ? then(true) : kWrong);
        move([offset = *at->second.at](const machine::Window& window, auto done) { window.withdraw(window.address + offset, std::move(done)); }, then);
    }

    // Asks the machine, and goes on when it has answered.
    template <class Ask>
    void move(Ask ask, std::function<std::uint32_t(bool)> then) {
        const auto number = ++moves_;
        moving_ = Moving{number, std::move(then)};
        auto done = [mail = mail_, number](bool d) { mail->put(Placed{number, d}); };
        const std::lock_guard lock(window_mutex_);    // the machine takes the addresses away under it
        if (window_) ask(*window_, std::move(done));
        else done(false);
    }
    void moved(const Placed& placed) {
        if (!moving_ || moving_->asked != placed.asked) return;    // asked before a reset
        const auto then = std::move(moving_->then);
        moving_.reset();
        const auto with = then(placed.done);
        std::vector<std::byte> body;
        if (with == kDoneMap) add(body, kCached, 4), add(body, 0, 4);
        answer(with, body);
    }

    // ── what a provider says ──

    void heard(Told& told) {
        const auto at = std::ranges::find(contexts_, told.meeting, [](const auto& c) { return c.second.meeting; });
        if (at == contexts_.end()) return;
        auto&      context = at->second;
        const bool lends   = lending_ && lending_->context == at->first;
        const bool given   = giving_ && giving_->context == at->first;
        if (!told.message || std::holds_alternative<provider::Ended>(*told.message) || std::holds_alternative<provider::Refused>(*told.message)) {
            end(context);
            if (lends) lending_.reset(), answer(kUnspecified);
            if (given) giving_.reset(), answer(kDone);    // the memory is there, if not for this one any more
        }
        else if (const auto* fence = std::get_if<gpu::Signalled>(&*told.message)) {
            if (given && giving_->fence == fence->number) giving_.reset(), answer(kDone);
            else if (auto asked = context.fences.extract(fence->number)) {
                asked.mapped().command->respond(kDone, {});
                asked.mapped().done(0);
            }
        }
        else if (const auto* lent = std::get_if<gpu::Lent>(&*told.message); lent && lends && lent->memory == lending_->id) {
            const auto [of, id, bytes] = *std::exchange(lending_, std::nullopt);
            if (told.file && lent->bytes >= bytes) return static_cast<void>(keep(id, {std::move(told.file), bytes, {of}, {}})), answer(kDone);
            if (context.with) context.with->say(provider::Forget{id});
            answer(kNoMemory);
        }
        else if (const auto* kept = std::get_if<gpu::Kept>(&*told.message); kept && lends && kept->memory == lending_->id) {
            lending_.reset();
            answer(kNoMemory);
        }
    }

    // The guest begins again: nothing it made is there. What it had asked is answered, though nobody hears it.
    void over() {
        for (auto& [id, context] : contexts_) end(context);
        contexts_.clear();
        {
            const std::lock_guard lock(window_mutex_);
            for (const auto& [id, resource] : resources_)
                if (resource.at && window_) window_->withdraw(window_->address + *resource.at, [](bool) {});
        }
        resources_.clear();
        held_ = 0;
        lending_.reset();
        giving_.reset();
        moving_.reset();
        if (front_.command) answer(kUnspecified);
        for (auto& asked : std::exchange(waiting_, {})) {
            front_ = std::move(asked);
            answer(kUnspecified);
        }
    }

    Cards                         cards_;
    std::uint64_t                 addresses_;
    std::vector<std::byte>        capabilities_;
    std::shared_ptr<Mail>         mail_;
    std::mutex                    window_mutex_;
    std::optional<machine::Window> window_;

    // The thread's own.
    std::map<std::uint32_t, Context>  contexts_;
    std::map<std::uint32_t, Resource> resources_;
    std::uint64_t                     held_ { 0 }, meetings_ { 0 }, fences_ { 0 }, moves_ { 0 };
    std::deque<Asked>                 waiting_;
    Asked                             front_ {};
    std::optional<Lending>            lending_;
    std::optional<Giving>             giving_;
    std::optional<Moving>             moving_;
    std::thread                       thread_;
};

void Render::Command::submit(std::function<void(std::size_t)> done) { server_.take(*this, std::move(done)); }

// ── the device ──────────────────────────────────────────────────────

Render::Render(Cards cards, std::uint64_t addresses)
    : Submitting("render", 16, 2, kVirgl | kBlob | kContextInit), server_(std::make_unique<Server>(std::move(cards), addresses)) {
    shares(kHostVisible, addresses);
    config_.resize(16);
    config_[12] = std::byte{1};    // no screen, one set of capabilities
}

Render::~Render() {
    abandon();
    server_.reset();
}

std::shared_ptr<Render::Request> Render::prepare(std::uint32_t, const Chain& chain) {
    auto command = std::make_shared<Command>(*server_, std::min(length(chain.readable), Command::kMost));
    gather(chain, 0, command->asked);
    return command;
}

void Render::reset() { server_->reset(); }
void Render::placing(const machine::Window& window) { server_->window(window); }
void Render::gone() {
    server_->window(std::nullopt);
    server_->reset();
}

}  // namespace openhal::virtio
