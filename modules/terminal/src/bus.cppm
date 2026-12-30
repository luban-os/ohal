// openhal.terminal.pty.bus: the looking side of openhal §10.7 -- a terminal that a program of its own provides on an
// openbus router, started here or already there, as a session: what is typed goes to it, and what it writes comes back.
export module openhal.terminal.pty.bus;

import std;
import openhal.terminal;
export import openhal.terminal.pty.session;

export namespace openhal::terminal::pty::bus {

// Where a terminal is offered. `router` is where the router's stream socket is: the router listens on `unix:<router>`
// (an ok image's `local:` names are another kind of socket, which a system's program does not reach), and
// openhal-terminal reaches it as `local:<router>`.
struct At {
    std::string router;
    std::string path;    // the terminal's endpoint on it (§10.2)
};

// A session whose program is another's child: it may be left running and joined again (§10.6).
class Joined : public Session {
public:
    // Looks no longer: the program goes on, and nothing more is told.
    virtual void leave() = 0;
};

// Whether the program goes on when this process ends: one that does may be joined again; one bound to it ends with it,
// as a program on a terminal of this process's own does.
enum class Lifetime : std::uint8_t { own, bound };

// Starts `maker` (openhal-terminal) with `program` on it, offered at `at`, and looks at it. As a session of this
// system's: destroying it ends the program, and `ended` has been told when that returns.
std::expected<std::unique_ptr<Joined>, std::string> start(const At& at, const std::filesystem::path& maker, const Program& program,
                                                          Size size, Output output, Ended ended, Lifetime lifetime = Lifetime::own);
// Looks at the terminal offered there: given what is kept of it, then what is written.
std::expected<std::unique_ptr<Joined>, std::string> join(const At& at, Size size, Output output, Ended ended);

}  // namespace openhal::terminal::pty::bus

module :private;

import mcpplibs.os.process;
import luban.xbus.node;
import nlohmann.json;
import openbus;

namespace openhal::terminal::pty::bus {

namespace {

namespace os = mcpplibs::os;
namespace xbus = luban::xbus;
using Json = nlohmann::json;
using namespace std::chrono_literals;

constexpr auto kPatience = 15s;    // for a router, a maker and an endpoint to answer

// One node to each router, shared by the sessions on it.
std::expected<std::shared_ptr<xbus::Node>, std::string> node_on(const std::string& router) {
    static std::mutex                                        lock;
    static std::map<std::string, std::weak_ptr<xbus::Node>>  nodes;
    const std::scoped_lock held{lock};
    if (auto had = nodes[router].lock()) return had;
    auto made = xbus::Node::connect({.name = "openhal.terminal", .actor = "program:openhal.terminal",
                                     .router = xbus::Address{"unix", router}, .telemetry = false, .patient = true});
    if (!made) return std::unexpected(made.error());
    for (const auto until = std::chrono::steady_clock::now() + kPatience; !(*made)->connected();) {
        if (std::chrono::steady_clock::now() > until) return std::unexpected(std::format("no openbus router answers at unix:{}", router));
        std::this_thread::sleep_for(10ms);
    }
    nodes[router] = *made;
    return std::move(*made);
}

class Looking final : public Joined {
public:
    Looking(At at, std::shared_ptr<xbus::Node> node, Output output, Ended ended, std::optional<os::process::process> maker)
        : at_(std::move(at)), node_(std::move(node)), output_(std::move(output)), ended_(std::move(ended)), maker_(std::move(maker)) {}
    ~Looking() override {
        if (!left_ && !told_) (void)ask(Json{{"op", "close"}});    // ends the program: it is told as any end is
        if (reader_.joinable()) {
            if (reader_.get_id() == std::this_thread::get_id()) reader_.detach();    // destroyed from what it told
            else reader_.join();
        }
        forget();
        if (maker_) (void)maker_->wait_for(5s);
    }

    std::expected<void, std::string> look(Size size) {
        // The end is an event kept at the control's path (§10.3): heard whether it came before or comes after.
        subscription_ = node_->subscribe(at_.path + "/control", [state = state_](const xbus::Message& said) {
            const auto event = Json::parse(said.body, nullptr, false);
            if (!event.is_object() || event.value("event", std::string{}) != "ended") return;
            const std::scoped_lock held{state->lock};
            state->status = Status{.code = event.value("status", 0), .signalled = event.value("signalled", false)};
            state->changed.notify_all();
        });
        auto opened = open();
        if (!opened) return std::unexpected(opened.error());
        stream_ = std::make_shared<xbus::Stream>(std::move(*opened));
        (void)resize(size);
        reader_ = std::thread([this] { read(); });
        return {};
    }

    bool resize(Size size) override { return ask(Json{{"op", "resize"}, {"cols", size.cols}, {"rows", size.rows}}).has_value(); }
    bool type(std::span<const std::byte> typed) override {
        const auto stream = current();
        return stream && stream->write({reinterpret_cast<const char*>(typed.data()), typed.size()});
    }
    void leave() override {
        left_ = true;
        if (const auto stream = current()) stream->close();
        if (reader_.joinable()) reader_.join();
        forget();
        if (maker_) maker_->detach(), maker_.reset();
    }

private:
    // What the bus tells of the end, which may outlive the session that asked.
    struct State {
        std::mutex              lock;
        std::condition_variable changed;
        std::optional<Status>   status;
    };

    std::optional<Json> ask(const Json& what) {
        const auto answer = node_->call(at_.path + "/control", what.dump(), 2s);
        if (!answer || answer->empty()) return answer ? std::optional<Json>(Json::object()) : std::nullopt;
        auto read = Json::parse(answer->front(), nullptr, false);
        return read.is_discarded() ? std::nullopt : std::optional<Json>(std::move(read));
    }
    std::expected<xbus::Stream, std::string> open() {
        // A provider that is coming (or coming back to a router started anew) offers within a moment.
        for (const auto until = std::chrono::steady_clock::now() + kPatience;;) {
            auto opened = node_->open(at_.path);
            if (opened) return std::move(*opened);
            if (left_ || std::chrono::steady_clock::now() > until) return std::unexpected(std::format("no terminal is offered at {}: {}", at_.path, opened.error().message));
            std::this_thread::sleep_for(50ms);
        }
    }
    std::shared_ptr<xbus::Stream> current() {
        const std::scoped_lock held{streaming_};
        return stream_;
    }
    void forget() {
        if (subscription_) node_->unsubscribe(std::exchange(subscription_, 0));
    }
    std::optional<Status> heard(std::chrono::milliseconds patience) {
        std::unique_lock held{state_->lock};
        state_->changed.wait_for(held, patience, [&] { return state_->status.has_value(); });
        return state_->status;
    }

    void read() {
        for (auto stream = current(); !left_;) {
            const auto chunk = stream->read(100ms);
            if (chunk) {
                if (!chunk->bytes.empty()) output_(std::as_bytes(std::span(chunk->bytes)));
                continue;
            }
            if (!stream->ended()) continue;
            if (left_) return;
            if (const auto status = heard(2s)) return tell(*status);
            // The stream ended and the program did not: a looker that fell behind is let go and joins again, from a
            // cleared screen (§10.6). Nobody answering is a provider that has gone.
            const auto said = ask(Json{{"op", "describe"}});
            if (!said || !said->value("running", false)) return tell(heard(2s).value_or(lost()));
            auto again = open();
            if (!again) return tell(lost());
            static constexpr std::string_view cleared = "\x1b" "c";
            output_(std::as_bytes(std::span(cleared)));
            const std::scoped_lock held{streaming_};
            stream = stream_ = std::make_shared<xbus::Stream>(std::move(*again));
        }
    }
    // A provider that went without saying how: its status, where this started it.
    Status lost() {
        if (maker_)
            if (const auto done = maker_->wait_for(2s); done && *done) return Status{.code = (**done).code, .signalled = (**done).by_environment};
        return Status{.code = 1};
    }
    void tell(Status status) {
        told_ = true;
        ended_(status);
    }

    At                                  at_;
    std::shared_ptr<xbus::Node>         node_;
    Output                              output_;
    Ended                               ended_;
    std::optional<os::process::process> maker_;    // where this started it
    std::shared_ptr<State>              state_ = std::make_shared<State>();
    std::mutex                          streaming_;
    std::shared_ptr<xbus::Stream>       stream_;
    std::uint32_t                       subscription_ { 0 };
    std::atomic<bool>                   left_ { false }, told_ { false };
    std::thread                         reader_;
};

std::expected<std::unique_ptr<Joined>, std::string> looking(At at, std::shared_ptr<xbus::Node> node, Size size, Output output, Ended ended,
                                                            std::optional<os::process::process> maker) {
    auto out = std::make_unique<Looking>(std::move(at), std::move(node), std::move(output), std::move(ended), std::move(maker));
    if (auto looked = out->look(size); !looked) return std::unexpected(looked.error());
    return std::unique_ptr<Joined>(std::move(out));
}

}  // namespace

std::expected<std::unique_ptr<Joined>, std::string> join(const At& at, Size size, Output output, Ended ended) {
    auto node = node_on(at.router);
    if (!node) return std::unexpected(node.error());
    return looking(at, std::move(*node), size, std::move(output), std::move(ended), std::nullopt);
}

std::expected<std::unique_ptr<Joined>, std::string> start(const At& at, const std::filesystem::path& maker, const Program& program,
                                                          Size size, Output output, Ended ended, Lifetime lifetime) {
    if (program.argv.empty()) return std::unexpected("no program is named");
    auto node = node_on(at.router);
    if (!node) return std::unexpected(node.error());
    os::process::spawn_options how{.program = maker, .args = {"--bus", at.router, "--as", at.path, "--size", std::format("{}x{}", size.cols, size.rows)}};
    if (!program.cwd.empty()) how.args.append_range(std::array{std::string("--cwd"), program.cwd});
    how.args.push_back("--");
    how.args.append_range(program.argv);
    for (const auto& [name, value] : program.env) how.env.emplace_back(name, value);    // the program has the maker's
    how.in = os::process::stdio::null;
    how.own_unit = true;
    how.bound_lifetime = lifetime == Lifetime::bound;
    auto started = os::process::process::spawn(how);
    if (!started) return std::unexpected(std::format("{} cannot be started: {}", maker.string(), started.error().message()));
    std::string said;
    for (const auto until = std::chrono::steady_clock::now() + kPatience; !said.ends_with("ready\n");) {
        const auto piece = started->read_output_for(100ms);
        if (piece && *piece && !(*piece)->empty()) {
            said += **piece;
            continue;
        }
        if (piece && !*piece && std::chrono::steady_clock::now() < until) continue;
        const auto why = started->read_error_for(1s).value_or(std::nullopt).value_or("");
        return std::unexpected(why.empty() ? std::format("{} did not start a terminal", maker.string()) : why.substr(0, why.find('\n')));
    }
    return looking(at, std::move(*node), size, std::move(output), std::move(ended), std::move(*started));
}

}  // namespace openhal::terminal::pty::bus
