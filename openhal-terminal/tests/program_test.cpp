// The program openhal-terminal on a router of XBus: its program on a terminal that is left and joined
// again (openhal 0.6 §10), over openbus. Skipped where no program can be put on a terminal.
import std;
import mcpplibs.mtest;
import mcpplibs.os.process;
import openbus;
import luban.xbus.node;
import luban.xbus.router;
import nlohmann.json;

using namespace mcpplibs::mtest;
using namespace std::chrono_literals;
namespace os = mcpplibs::os;
namespace xbus = luban::xbus;
using Json = nlohmann::json;

namespace {

constexpr std::string_view kPath = "device/terminal/1";

std::string built() {
    const auto* given = std::getenv("MCPP_BIN_OPENHAL_TERMINAL");
    if (!given) skip("the program is given by `mcpp test`");
    return given;
}

// Skips the case where no program can be put on a terminal here.
void need_terminals() {
    os::process::spawn_options options;
    options.program = built();
    options.args = {"--check"};
    const auto asked = os::process::run(std::move(options));
    expect(fatal(asked.has_value()));
    if (!asked->status.success()) skip(asked->err);
}

// A router of its own, at a socket of its own.
struct Bus {
    std::filesystem::path at;
    std::unique_ptr<xbus::Router> router;
    std::atomic<bool> stop { false };
    std::thread run;

    Bus() {
        std::random_device random;
        // Short: a socket's name has little room, and a system's temporary directory is long.
        const auto base = std::filesystem::exists("/tmp") ? std::filesystem::path("/tmp") : std::filesystem::temp_directory_path();
        at = base / std::format("ot-{:08x}", random());
        std::filesystem::create_directories(at);
        up();
    }
    ~Bus() {
        down();
        std::error_code ignored;
        std::filesystem::remove_all(at, ignored);
    }
    std::string name() const { return (at / "bus.sock").string(); }
    xbus::Address address() const { return {"local", name()}; }
    void up() {
        stop = false;
        router = std::make_unique<xbus::Router>(xbus::RouterOptions{.root = "host/test", .listen = {address()}});
        const auto listening = router->listen();
        expect(fatal(listening.has_value())) << listening.error_or("");
        run = std::thread([this] { router->run(stop); });
    }
    void down() {
        stop = true;
        if (run.joinable()) run.join();
        router.reset();
    }
};

// One provider on `bus` over a program.
struct Terminal {
    os::process::process process;

    Terminal(const std::string& bus, std::vector<std::string> program, std::vector<std::string> before = {}) {
        os::process::spawn_options options;
        options.program = built();
        options.args = {"--bus", bus, "--as", std::string(kPath), "--size", "80x24"};
        options.args.append_range(before);
        options.args.push_back("--");
        options.args.append_range(program);
        options.out = os::process::stdio::pipe;
        options.err = os::process::stdio::pipe;
        options.bound_lifetime = true;
        auto started = os::process::process::spawn(options);
        expect(fatal(started.has_value()));
        process = std::move(*started);
    }
    // Said once, when the terminal is offered and the program runs on it.
    bool ready() {
        std::string said;
        const auto until = std::chrono::steady_clock::now() + 20s;
        while (std::chrono::steady_clock::now() < until && !said.contains("ready\n")) {
            const auto chunk = process.read_output_for(100ms);
            if (!chunk) return false;
            if (!*chunk) continue;
            if ((*chunk)->empty()) return false;    // it ended
            said += **chunk;
        }
        return said == "ready\n";
    }
    std::string errors() {
        std::string all;
        while (const auto chunk = process.read_error()) {
            if (chunk->empty()) break;
            all += *chunk;
        }
        return all;
    }
    // The status a shell would show, or -1 where it still runs.
    int status(std::chrono::milliseconds patience = 20s) {
        const auto ended = process.wait_for(patience);
        return ended && *ended ? (*ended)->shell_code() : -1;
    }
    bool running() {
        const auto ended = process.try_wait();
        return ended && !*ended;
    }
};

std::shared_ptr<xbus::Node> node_on(const Bus& bus) {
    auto node = xbus::Node::connect({.name = "test", .router = bus.address(), .telemetry = false});
    expect(fatal(node.has_value())) << node.error_or("");
    return *node;
}

// One who looks: what it was given, in order.
struct Look {
    xbus::Stream stream;
    std::string text;

    static Look at(xbus::Node& node, std::uint64_t window = 1u << 20) {
        const auto until = std::chrono::steady_clock::now() + 15s;
        for (;;) {
            auto opened = node.open(std::string(kPath), {}, {.window = window});
            if (opened) return Look{*opened, {}};
            expect(fatal(std::chrono::steady_clock::now() < until)) << opened.error().message;
            std::this_thread::sleep_for(50ms);
        }
    }
    void take(std::chrono::milliseconds patience) {
        if (const auto chunk = stream.read(patience)) text += chunk->bytes;
    }
    bool shows(std::string_view what, std::chrono::seconds patience = 15s) {
        const auto until = std::chrono::steady_clock::now() + patience;
        while (!text.contains(what) && std::chrono::steady_clock::now() < until) {
            take(100ms);
            if (stream.ended()) {
                while (const auto chunk = stream.read(0ms)) text += chunk->bytes;
                break;
            }
        }
        return text.contains(what);
    }
    // Everything until the stream's end.
    bool ends(std::chrono::seconds patience = 15s) {
        const auto until = std::chrono::steady_clock::now() + patience;
        while (std::chrono::steady_clock::now() < until) {
            if (const auto chunk = stream.read(100ms)) text += chunk->bytes;
            else if (stream.ended()) return true;
        }
        return false;
    }
    bool type(std::string_view line) { return stream.write(line); }
};

// What is told at the control's path.
struct Events {
    std::mutex lock;
    std::condition_variable told;
    std::vector<Json> all;

    explicit Events(xbus::Node& node) {
        node.subscribe(std::string(kPath) + "/control", [this](const xbus::Message& message) {
            const std::scoped_lock held{lock};
            all.push_back(Json::parse(message.body, nullptr, false));
            told.notify_all();
        });
    }
    std::optional<Json> end() {
        std::unique_lock held{lock};
        told.wait_for(held, 15s, [&] { return !all.empty(); });
        return all.empty() ? std::nullopt : std::optional(all.front());
    }
};

std::expected<Json, std::string> control(xbus::Node& node, const Json& asked) {
    const auto answered = node.call(std::string(kPath) + "/control", asked.dump(), 10s,
                                    static_cast<std::uint16_t>(openbus::Codec::json));
    if (!answered) return std::unexpected(answered.error().message);
    if (answered->empty()) return std::unexpected("no reply");
    return Json::parse(answered->front(), nullptr, false);
}

std::vector<std::string> shell(std::string script) { return {"sh", "-c", std::move(script)}; }

// Answers each line it reads, with its own number, and ends at `quit`.
std::vector<std::string> answering() {
    return shell("while IFS= read -r line; do case \"$line\" in quit) exit 3 ;; *) echo \"got $line by $$;\" ;; esac; done");
}

}  // namespace

UTest Provider__SaysWhetherATerminalCanBeMade{"Provider.SaysWhetherATerminalCanBeMade", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    os::process::spawn_options options;
    options.program = built();
    options.args = {"--check"};
    const auto asked = os::process::run(std::move(options));
    expect(fatal(asked.has_value()));
    if (asked->status.success()) expect(asked->out.contains("can be made")) << asked->out;
    else {
        expect(eq(asked->status.code, 69)) << asked->err;
        expect(!asked->err.empty());
    }
}};

UTest Provider__KeepsWhatWasWrittenAndFollows{"Provider.KeepsWhatWasWrittenAndFollows", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), shell("echo early; sleep 1; echo late; IFS= read -r x; echo \"last $x\"")};
    expect(fatal(terminal.ready()));
    std::this_thread::sleep_for(300ms);    // `early` was written before anyone looked
    const auto node = node_on(bus);
    Events events{*node};
    auto look = Look::at(*node);
    expect(look.shows("late")) << look.text;
    expect(look.text.contains("early")) << look.text;
    expect(look.type("end\n"));
    expect(look.ends()) << look.text;
    expect(look.text.ends_with("last end\r\n")) << look.text;
    const auto told = events.end();
    expect(fatal(told.has_value()));
    expect(*told == Json{{"event", "ended"}, {"status", 0}, {"signalled", false}}) << told->dump();
    expect(eq(terminal.status(), 0));
}};

UTest Provider__TakesWhatIsTypedAndANewSize{"Provider.TakesWhatIsTypedAndANewSize", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    // Says each new size it is told of (SIGWINCH), and each line it reads.
    Terminal terminal{bus.name(), shell("trap 'echo \"winch $(stty size)\"' WINCH; stty -echo; echo up; while :; do sleep 0.1; done")};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus);
    Events events{*node};
    auto look = Look::at(*node);
    expect(look.shows("up")) << look.text;

    const auto resized = control(*node, {{"op", "resize"}, {"cols", 100}, {"rows", 30}});
    expect(fatal(resized.has_value())) << resized.error_or("");
    expect(*resized == Json{{"cols", 100}, {"rows", 30}}) << resized->dump();
    expect(look.shows("winch 30 100")) << look.text;
    const auto is = control(*node, {{"op", "describe"}});
    expect(fatal(is.has_value())) << is.error_or("");
    expect(*is == Json{{"kind", "virtual"}, {"cols", 100}, {"rows", 30}, {"running", true}}) << is->dump();

    for (const auto& [asked, why] : std::initializer_list<std::pair<Json, std::string_view>>{
             {{{"op", "start"}, {"argv", {"true"}}}, "the program was given"},
             {{{"op", "open"}, {"cols", 80}, {"rows", 24}}, "the program was given"},
             {{{"op", "resize"}, {"cols", 0}, {"rows", 30}}, "1 to 65535"},
             {{{"op", "resize"}, {"cols", "wide"}}, "1 to 65535"},
             {{{"op", "fly"}}, "describe, resize and close"},
             {Json(7), "describe, resize and close"}}) {
        const auto refused = control(*node, asked);
        expect(!refused && refused.error().contains(why)) << asked.dump() << " " << refused.error_or("done");
    }

    expect(look.type("\x03"));    // the terminal's interrupt, to the program in its foreground
    expect(look.ends()) << look.text;
    const auto told = events.end();
    expect(fatal(told.has_value()));
    expect(*told == Json{{"event", "ended"}, {"status", 2}, {"signalled", true}}) << told->dump();
    expect(eq(terminal.status(), 128 + 2));
}};

UTest Provider__IsLeftAndJoinedAgain{"Provider.IsLeftAndJoinedAgain", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), answering()};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus);
    auto first = Look::at(*node);
    expect(first.type("one\n"));
    expect(first.shows("got one")) << first.text;
    first.stream.close();
    std::this_thread::sleep_for(200ms);
    expect(terminal.running()) << "leaving does not end the program";
    auto second = Look::at(*node);
    expect(second.shows("got one")) << "what was written is kept: " << second.text;
    expect(second.type("two\n"));
    expect(second.shows("got two")) << second.text;
    expect(second.type("quit\n"));
    expect(second.ends());
    expect(eq(terminal.status(), 3));
}};

UTest Provider__TwoLookAtOnce{"Provider.TwoLookAtOnce", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), answering()};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus);
    auto a = Look::at(*node);
    auto b = Look::at(*node);
    expect(a.type("from-a\n"));
    expect(a.shows("got from-a") && b.shows("got from-a")) << a.text << b.text;
    expect(b.type("from-b\n"));
    expect(a.shows("got from-b") && b.shows("got from-b")) << a.text << b.text;
    expect(a.type("quit\n"));
    expect(a.ends() && b.ends());
    expect(eq(terminal.status(), 3));
}};

UTest Provider__ASlowLookerHoldsNothingBack{"Provider.ASlowLookerHoldsNothingBack", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    // 200 writes of 64 KiB, some 13 MB: more than is kept for one who takes none.
    Terminal terminal{bus.name(), shell("IFS= read -r x; i=0; while [ $i -lt 200 ]; do head -c 65536 /dev/zero | tr '\\0' x; "
                                        "i=$((i+1)); sleep 0.01; done; echo; echo DONE; IFS= read -r x")};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus);
    auto slow = Look::at(*node, 4096);    // grants 4 KiB and reads nothing
    auto quick = Look::at(*node);
    expect(quick.type("go\n"));
    expect(quick.shows("DONE", 90s)) << "the program ran on: " << quick.text.size();
    expect(eq(std::ranges::count(quick.text, 'x'), std::ptrdiff_t{200 * 65536})) << "the other was given all";
    const auto until = std::chrono::steady_clock::now() + 10s;
    while (!slow.stream.ended() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(50ms);
    expect(slow.stream.ended()) << "one that takes nothing is let go";
    auto again = Look::at(*node);
    expect(again.shows("DONE")) << "and may join again";
    expect(quick.type("\n"));
    expect(quick.ends() && again.ends());
    expect(eq(terminal.status(), 0));
}};

UTest Provider__OutlivesARouterThatEnds{"Provider.OutlivesARouterThatEnds", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), answering()};
    expect(fatal(terminal.ready()));
    std::string said;
    {
        const auto node = node_on(bus);
        auto look = Look::at(*node);
        expect(look.type("one\n"));
        expect(look.shows(";")) << look.text;
        const auto by = look.text.find("got one by ") + std::string_view("got one by ").size();
        said = look.text.substr(by, look.text.find(';', by) - by);
    }
    bus.down();
    std::this_thread::sleep_for(1500ms);
    expect(terminal.running()) << "the program notices nothing";
    bus.up();
    const auto node = node_on(bus);
    Events events{*node};
    auto again = Look::at(*node);
    expect(again.shows("got one")) << again.text;
    expect(again.type("two\n"));
    expect(again.shows("got two")) << again.text;
    expect(again.shows("got two by " + said + ";")) << "the same program: " << again.text;
    expect(again.type("quit\n"));
    expect(again.ends());
    expect(events.end().has_value());
    expect(eq(terminal.status(), 3));
}};

// All that a program wrote reaches whoever looks before the stream ends, however much of it was still on
// its way when the program ended: to one that takes it as it comes, and to one that begins a second later.
UTest Provider__GivesAllOfItsOutputBeforeTheEnd{"Provider.GivesAllOfItsOutputBeforeTheEnd", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), shell("IFS= read -r x; head -c 3145728 /dev/zero | tr '\\0' x; echo; echo LAST; exit 4")};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus);
    auto quick = Look::at(*node);
    auto late = Look::at(*node, 1u << 18);
    expect(quick.type("go\n"));
    expect(quick.ends(60s)) << quick.text.size();
    std::this_thread::sleep_for(1s);
    expect(late.ends(60s)) << late.text.size();
    for (const Look* look : {&quick, &late}) {
        expect(eq(std::ranges::count(look->text, 'x'), std::ptrdiff_t{3145728}));
        expect(look->text.ends_with("LAST\r\n")) << look->text.substr(look->text.size() - std::min<std::size_t>(look->text.size(), 40));
    }
    expect(eq(terminal.status(), 4));
}};

UTest Provider__TellsAProgramsEndToWhoComesAfterIt{"Provider.TellsAProgramsEndToWhoComesAfterIt", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), shell("echo gone-already; exit 5")};
    expect(fatal(terminal.ready()));
    std::this_thread::sleep_for(500ms);
    const auto node = node_on(bus);
    Events events{*node};
    const auto told = events.end();    // retained at the control's path
    expect(fatal(told.has_value()));
    expect(*told == Json{{"event", "ended"}, {"status", 5}, {"signalled", false}}) << told->dump();
    const auto is = control(*node, {{"op", "describe"}});
    expect(fatal(is.has_value())) << is.error_or("");
    expect((*is)["running"] == false && (*is)["ended"] == Json{{"status", 5}, {"signalled", false}}) << is->dump();
    auto late = Look::at(*node);
    expect(late.ends()) << late.text;
    expect(late.text.contains("gone-already")) << late.text;
    expect(eq(terminal.status(), 5));
}};

UTest Provider__EndsSoonAfterItsProgramWhenNobodyLooks{"Provider.EndsSoonAfterItsProgramWhenNobodyLooks", tag{"terminal"},
                                                       clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    const auto since = std::chrono::steady_clock::now();
    Terminal terminal{bus.name(), shell("kill -TERM $$")};
    expect(fatal(terminal.ready()));
    expect(eq(terminal.status(), 128 + 15));
    const auto taken = std::chrono::steady_clock::now() - since;
    expect(taken >= 4s && taken < 15s) << std::chrono::duration_cast<std::chrono::milliseconds>(taken).count();
}};

UTest Provider__ClosingEndsItsProgram{"Provider.ClosingEndsItsProgram", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), shell("echo up; sleep 100")};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus);
    Events events{*node};
    auto look = Look::at(*node);
    expect(look.shows("up"));
    const auto closed = control(*node, {{"op", "close"}});
    expect(closed.has_value()) << closed.error_or("");
    expect(look.ends()) << look.text;
    const auto told = events.end();
    expect(fatal(told.has_value()));
    expect((*told)["signalled"] == true && (*told)["status"] == 1) << told->dump();    // hung up
    expect(eq(terminal.status(), 128 + 1));
}};

UTest Provider__StartsNothingWhereNoBusAnswers{"Provider.StartsNothingWhereNoBusAnswers", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    const auto marker = bus.at / "started";
    Terminal terminal{(bus.at / "nobody.sock").string(), {"touch", marker.string()}};
    expect(eq(terminal.status(30s), 75));
    const auto why = terminal.errors();
    expect(why.contains("no openbus router answers")) << why;
    expect(!std::filesystem::exists(marker)) << "nothing was started";
}};

UTest Provider__SaysWhyNothingRuns{"Provider.SaysWhyNothingRuns", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal missing{bus.name(), {"/no/such/program"}};
    expect(eq(missing.status(), 127));
    const auto why = missing.errors();
    expect(why.contains("is not a program")) << why;
    Terminal nowhere{bus.name(), shell("true"), {"--cwd", "/no/such/directory"}};
    expect(eq(nowhere.status(), 127));
    Terminal odd{bus.name(), shell("true"), {"--size", "0x3"}};
    expect(eq(odd.status(), 2));
    const auto node = node_on(bus);
    const auto offered = node->resolve("device/terminal/**");
    expect(fatal(offered.has_value()));
    expect(offered->empty()) << "nothing is offered of what did not start";
}};
