// openhal.terminal.pty.serve: one terminal given on openbus (openhal 0.6 §10) by a program of its own. The
// program it is started with runs on the terminal from the start and outlives whoever looks; the terminal is a
// stream at its path and its control beside it (§10.2, §10.3). The node connects again to a router that ended,
// and the program notices nothing.
export module openhal.terminal.pty.serve;

import std;
import openhal.terminal;

export namespace openhal::terminal::pty {

// How the provider ends when the status is not its program's (which is 128 and the signal's number where a
// signal ended it). `ready`, said once on standard output, tells the two apart: before it the status is the
// provider's.
inline constexpr int kBadArguments = 2;     // the arguments are not understood
inline constexpr int kNoTerminal = 69;      // no program can be put on a terminal here
inline constexpr int kNotOffered = 73;      // the router refuses the path
inline constexpr int kNoBus = 75;           // no router answers
inline constexpr int kNotStarted = 127;     // the program cannot be started

struct Served {
    std::string bus;      // the local name of an openbus router
    std::string path;     // where the terminal is offered on it
    Size        size;
    Program     program;
};

// Runs until the program has ended and those who look have been told, and gives the program's status.
int serve(const Served& asked);

}  // namespace openhal::terminal::pty

module :private;

import openbus;
import openhal.terminal.pty;
import openhal.terminal.pty.session;
import luban.xbus.node;
import nlohmann.json;

namespace openhal::terminal::pty {

namespace {

namespace xbus = luban::xbus;
using Json = nlohmann::json;
using namespace std::chrono_literals;

constexpr auto kBusPatience = 10s;    // for a router to answer before anything is started
constexpr auto kLinger = 5s;          // after the program ended: for who looks, or comes to
// XBus sends the end of a stream ahead of data still on its way (the end is a control frame, data is bulk):
// the end follows the last of the output by a moment.
constexpr auto kSettle = 250ms;
constexpr std::size_t kBehind = 8u << 20;    // the most kept for a looker that has not taken it
constexpr std::size_t kPiece = 64u << 10;

constexpr auto kJson = static_cast<std::uint16_t>(openbus::Codec::json);

Json ended_of(Status status) { return Json{{"status", status.code}, {"signalled", status.signalled}}; }

// One who looks, over one stream. What is written is queued and written by a thread of its own, so it holds
// back neither the program nor another; what it types is read by a second. A looker that falls further behind
// than kBehind is let go and may join again.
class Looker final : public Viewer {
public:
    Looker(xbus::Stream stream, Provider& provider, std::uint32_t number, std::shared_future<void> started)
        : stream_(std::move(stream)), provider_(provider), number_(number), started_(std::move(started)) {}
    ~Looker() override {
        stop();
        if (writer_.joinable()) writer_.join();
        if (reader_.joinable()) reader_.join();
    }

    void start() {
        writer_ = std::thread([this] { write(); });
        reader_ = std::thread([this] { read(); });
    }

    void output(std::span<const std::byte> written) override {
        const std::scoped_lock held{lock_};
        if (over_) return;
        if (pending_.size() + written.size() > kBehind) {
            over_ = true;
            stream_.close();    // wakes a write that waits for it
        } else {
            pending_.append(reinterpret_cast<const char*>(written.data()), written.size());
        }
        changed_.notify_all();
    }
    void ended(Status) override {
        const std::scoped_lock held{lock_};
        ended_ = true;
        changed_.notify_all();
    }

    bool done() const { return wrote_ && read_; }    // neither thread runs on
    bool told() const { return told_; }              // it was given all, and the program's end

private:
    bool over() {
        const std::scoped_lock held{lock_};
        return over_;
    }
    void stop() {
        {
            const std::scoped_lock held{lock_};
            over_ = true;
        }
        stream_.close();
        changed_.notify_all();
    }

    void write() {
        std::unique_lock held{lock_};
        for (;;) {
            changed_.wait(held, [&] { return over_ || ended_ || !pending_.empty(); });
            if (over_) break;
            if (pending_.empty()) {    // the program has ended and all it wrote is on its way
                told_ = true;
                changed_.wait_for(held, kSettle, [&] { return over_; });
                break;
            }
            const auto taken = std::exchange(pending_, {});
            held.unlock();
            bool took = true;
            for (std::size_t at = 0; took && at < taken.size(); at += kPiece)
                took = stream_.write(std::string_view(taken).substr(at, kPiece), std::chrono::hours(24));
            held.lock();
            if (!took) break;
        }
        held.unlock();
        stop();
        wrote_ = true;
    }

    void read() {
        while (!over() && started_.wait_for(20ms) != std::future_status::ready) {}
        while (!over()) {
            const auto chunk = stream_.read(100ms);
            if (chunk) {
                if (!chunk->bytes.empty())
                    (void)provider_.type(number_, std::as_bytes(std::span(chunk->bytes)));    // nobody takes it: dropped
            } else if (stream_.ended()) {
                break;
            }
        }
        stop();    // the looker left
        read_ = true;
    }

    xbus::Stream             stream_;
    Provider&                provider_;
    std::uint32_t            number_;
    std::shared_future<void> started_;
    std::mutex               lock_;
    std::condition_variable  changed_;
    std::string              pending_;
    bool                     over_ { false };     // nothing more goes to it
    bool                     ended_ { false };    // the program has
    std::atomic<bool>        told_ { false }, wrote_ { false }, read_ { false };
    std::thread              writer_, reader_;
};

class Server final : public Viewer {
public:
    explicit Server(const Served& asked) : asked_(asked), size_(asked.size) {}

    int run() {
        if (const auto why = make(); why != 0) return why;
        std::cout << "ready\n" << std::flush;
        serve_until_told();
        const int status = status_->signalled ? 128 + status_->code : status_->code;
        close();
        return status;
    }

    // What is written is the lookers'; this is told only of the end.
    void output(std::span<const std::byte>) override {}
    void ended(Status status) override {
        const std::scoped_lock held{lock_};
        status_ = status;
        changed_.notify_all();
    }

private:
    int fail(int status, std::string_view why) {
        std::println(std::cerr, "openhal-terminal: {}", why);
        close();
        return status;
    }

    // The bus, the terminal, what is offered and the program on it, in that order: nothing is started where
    // nothing can be offered. 0, or the status of what failed.
    int make() {
        if (const auto why = unavailable(); !why.empty()) return fail(kNoTerminal, why);
        if (!openbus::valid_path(asked_.path) || !openbus::valid_path(asked_.path + "/control"))
            return fail(kNotOffered, std::format("`{}` is no path of openbus", asked_.path));
        auto node = xbus::Node::connect({.name = "openhal-terminal", .actor = "program:openhal-terminal",
                                         .router = xbus::Address{"local", asked_.bus}, .telemetry = false, .patient = true});
        if (!node) return fail(kNoBus, node.error());
        node_ = *node;
        const auto until = std::chrono::steady_clock::now() + kBusPatience;
        while (!node_->connected() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(10ms);
        if (!node_->connected()) return fail(kNoBus, std::format("no openbus router answers at local:{}", asked_.bus));

        provider_ = make_provider();
        const auto number = provider_->open(asked_.size);
        if (!number) return fail(kNoTerminal, number.error());
        number_ = *number;
        (void)provider_->join(number_, *this);

        const auto name = asked_.program.argv.front().substr(asked_.program.argv.front().find_last_of('/') + 1);
        const auto offered = node_->offer(asked_.path + "/control",
                                          {.retained = true, .codec = kJson, .verb = "terminal-control", .effect = "irreversible",
                                           .interfaces = {"openhal.terminal-control@0.5"}},
                                          [this](xbus::Call call) { control(call); });
        if (!offered) return fail(kNotOffered, offered.error().message);
        const auto streamed = node_->offer_stream(asked_.path,
                                                  {.verb = "terminal", .effect = "irreversible",
                                                   .interfaces = {"openhal.terminal@0.5"},
                                                   .properties = {{"terminal-kind", "virtual"}, {"name", name}}},
                                                  [this](xbus::Stream stream) { look(std::move(stream)); });
        if (!streamed) return fail(kNotOffered, streamed.error().message);

        if (const auto started = provider_->start(number_, asked_.program); !started) return fail(kNotStarted, started.error());
        started_.set_value();
        return 0;
    }

    void look(xbus::Stream stream) {
        auto looker = std::make_shared<Looker>(stream, *provider_, number_, has_started_);
        looker->start();
        if (!provider_->join(number_, *looker)) return;    // closed: the looker's destructor ends its stream
        const std::scoped_lock held{lock_};
        lookers_.push_back(std::move(looker));
        changed_.notify_all();
    }

    void control(const xbus::Call& call) {
        const auto asked = Json::parse(call.body(), nullptr, false);
        const auto op = asked.is_object() && asked.contains("op") && asked["op"].is_string() ? asked["op"].get<std::string>() : std::string();
        const auto reply = [&](const Json& answer) {
            call.reply(answer.dump(), kJson);
            call.end();
        };
        if (op == "describe") {
            const std::scoped_lock held{lock_};
            Json answer{{"kind", std::string(name_of(Kind::virtual_terminal))}, {"cols", size_.cols}, {"rows", size_.rows}, {"running", !status_}};
            if (status_) answer["ended"] = ended_of(*status_);
            return reply(answer);
        }
        if (op == "resize") {
            const auto side = [&](const char* key) -> std::uint16_t {
                if (!asked.contains(key) || !asked[key].is_number_integer()) return 0;
                const auto value = asked[key].get<std::int64_t>();
                return value > 0 && value <= 0xffff ? static_cast<std::uint16_t>(value) : 0;
            };
            const Size size{side("cols"), side("rows")};
            if (size.cols == 0 || size.rows == 0) {
                call.fail(openbus::ErrorCode::malformed, "a resize names cols and rows, each of 1 to 65535");
                return;
            }
            if (const auto resized = provider_->resize(number_, size); !resized) {
                call.fail(openbus::ErrorCode::gone, resized.error());
                return;
            }
            const std::scoped_lock held{lock_};
            size_ = size;
            return reply(Json{{"cols", size.cols}, {"rows", size.rows}});
        }
        if (op == "close") {
            reply(Json::object());    // before it: the end comes after the answer to what ended it
            const std::scoped_lock held{lock_};
            closing_ = true;
            changed_.notify_all();
            return;
        }
        if (op == "open" || op == "start") {
            call.fail(openbus::ErrorCode::denied, "the program was given: this terminal was made with it");
            return;
        }
        call.fail(openbus::ErrorCode::malformed, "a terminal's control takes describe, resize and close");
    }

    // Until the program has ended and whoever looks has been given all of it and its end, or kLinger has
    // passed since.
    void serve_until_told() {
        std::optional<std::chrono::steady_clock::time_point> ended_at;
        std::string told_router;
        bool closed = false, told = false;
        std::unique_lock held{lock_};
        for (;;) {
            changed_.wait_for(held, 50ms);
            if (closing_ && !closed) {
                closed = true;
                held.unlock();
                (void)provider_->close(number_);    // ends the program: it is told as any end is
                held.lock();
            }
            if (status_ && !ended_at) ended_at = std::chrono::steady_clock::now();
            // The end, to each router that answers: a retained event at the control's path (§10.3).
            if (status_ && node_->connected()) {
                if (const auto router = node_->router(); router != told_router) {
                    told_router = router;
                    Json event = ended_of(*status_);
                    event["event"] = "ended";
                    (void)node_->publish(asked_.path + "/control", event.dump(), kJson);
                }
            }
            std::vector<std::shared_ptr<Looker>> gone;
            std::erase_if(lookers_, [&](const std::shared_ptr<Looker>& looker) {
                if (!looker->done()) return false;
                gone.push_back(looker);
                return true;
            });
            if (!gone.empty()) {
                held.unlock();
                for (const auto& looker : gone) {
                    provider_->leave(number_, *looker);
                    told = told || looker->told();
                }
                gone.clear();
                held.lock();
            }
            if (ended_at && ((told && lookers_.empty()) || std::chrono::steady_clock::now() - *ended_at >= kLinger)) return;
        }
    }

    void close() {
        if (node_) {
            std::this_thread::sleep_for(100ms);    // what was said last leaves before the connection does
            node_->close();                        // no one new looks or asks from here
        }
        for (const auto& looker : lookers_) provider_->leave(number_, *looker);
        lookers_.clear();
        if (provider_) (void)provider_->close(number_);
    }

    const Served&                        asked_;
    std::shared_ptr<xbus::Node>          node_;
    std::unique_ptr<Provider>            provider_;
    std::uint32_t                        number_ { 0 };
    std::promise<void>                   started_;
    std::shared_future<void>             has_started_ { started_.get_future().share() };
    std::mutex                           lock_;
    std::condition_variable              changed_;
    Size                                 size_;
    std::optional<Status>                status_;
    bool                                 closing_ { false };
    std::vector<std::shared_ptr<Looker>> lookers_;
};

}  // namespace

int serve(const Served& asked) {
    Server server{asked};
    return server.run();
}

}  // namespace openhal::terminal::pty
