// The program openhal-terminal on a router of XBus: its program on a terminal that is left and joined
// again (openhal §10), over openbus. The programs on the terminals are copies of this one (mtest's
// children), so they are the same on every system. Skipped where no program can be put on a terminal.
import std;
import mcpplibs.mtest;
import mcpplibs.os.env;
import mcpplibs.os.platform;
import mcpplibs.os.process;
import mcpplibs.os.terminal;
import openbus;
import luban.xbus.node;
import luban.xbus.router;
import nlohmann.json;
import openhal.terminal;
import openhal.terminal.pty.bus;
import openhal.terminal.pty.session;

using namespace mcpplibs::mtest;
using namespace std::chrono_literals;
namespace os = mcpplibs::os;
namespace xbus = luban::xbus;
using Json = nlohmann::json;

namespace {

constexpr std::string_view kPath = "device/terminal/1";

void say(std::string_view line) { std::cout << line << '\n' << std::flush; }

// A line as it was typed, without what ends it.
std::optional<std::string> heard() {
    std::string line;
    if (!std::getline(std::cin, line)) return std::nullopt;
    if (line.ends_with('\r')) line.pop_back();
    return line;
}

const child early {"openhal.terminal.early", [](std::vector<std::string>) {
    say("early");
    std::this_thread::sleep_for(1s);
    say("late");
    say("last " + heard().value_or("nothing"));
    return 0;
}};

// Says the terminal's size, and each new one.
const child sized {"openhal.terminal.sized", [](std::vector<std::string>) {
    say("up");
    for (std::string before;;) {
        if (const auto size = os::terminal::size())
            if (auto now = std::format("{}x{}", size->columns, size->rows); now != before) say("now " + (before = std::move(now)));
        std::this_thread::sleep_for(50ms);
    }
    return 0;
}};

// Answers each line it reads, with a number of its own, and ends at `quit`.
const child answers {"openhal.terminal.answers", [](std::vector<std::string>) {
    const auto own = std::to_string(std::random_device{}());
    while (const auto line = heard()) {
        if (*line == "quit") return 3;
        say(std::format("got {} by {};", *line, own));
    }
    return 1;
}};

// 200 writes of 64 KiB, some 13 MB: more than is kept for one who takes none.
const child floods {"openhal.terminal.floods", [](std::vector<std::string>) {
    (void)heard();
    const std::string piece(65536, 'x');
    for (int i = 0; i < 200; ++i) {
        std::cout << piece << std::flush;
        std::this_thread::sleep_for(10ms);
    }
    say("");
    say("DONE");
    (void)heard();
    return 0;
}};

constexpr int kLines = 20000;

const child lines {"openhal.terminal.lines", [](std::vector<std::string>) {
    (void)heard();
    const std::string filling(50, 'x');
    for (int i = 0; i < kLines; ++i) std::cout << std::format("n={:05};", i) << filling << '\n';
    say("LAST");
    return 4;
}};

const child gone {"openhal.terminal.gone", [](std::vector<std::string>) {
    say("gone-already");
    return 5;
}};

// Ends at once: by a signal where there are signals (15, the request to end), else with a status of its own.
const child quits {"openhal.terminal.quits", [](std::vector<std::string>) {
    if constexpr (!os::is_windows) std::raise(15);
    return 7;
}};

const child waits {"openhal.terminal.waits", [](std::vector<std::string>) {
    say("up");
    std::this_thread::sleep_for(100s);
    return 0;
}};

const child touches {"openhal.terminal.touches", [](std::vector<std::string> args) {
    std::ofstream(args.at(0)) << "started";
    return 0;
}};

const child nothing {"openhal.terminal.nothing", [](std::vector<std::string>) { return 0; }};

const child says {"openhal.terminal.says", [](std::vector<std::string> args) {
    for (const auto& word : args) say(word);
    return 0;
}};

// A router of XBus at the path it is given, until it is ended.
const child routes {"openhal.terminal.routes", [](std::vector<std::string> args) {
    xbus::Router router{xbus::RouterOptions{.root = "host/test", .listen = {{"unix", args.at(0)}}, .permissions = xbus::Permissions::all()}};
    if (const auto listening = router.listen(); !listening) {
        say(listening.error());
        return 1;
    }
    say("listening");
    std::atomic<bool> stop { false };
    router.run(stop);
    return 0;
}};

std::vector<std::string> copy(std::string_view name, const std::vector<std::string>& args = {}) { return child_command(name, args); }

// The text of what was written, without its control sequences: a system that draws the screen itself moves the
// cursor between what it draws.
std::string plain(std::string_view written) {
    std::string text;
    for (std::size_t i = 0; i < written.size(); ++i) {
        if (written[i] != '\x1b') {
            if (written[i] != '\r') text += written[i];
            continue;
        }
        if (++i >= written.size()) break;
        if (written[i] == '[') {
            std::size_t end = i + 1;
            while (end < written.size() && (written[end] < 0x40 || written[end] > 0x7e)) ++end;
            if (end >= written.size()) break;
            if (written[end] == 'C') {    // over blanks
                int blanks = 0;
                std::from_chars(written.data() + i + 1, written.data() + end, blanks);
                text.append(static_cast<std::size_t>(std::max(blanks, 1)), ' ');
            } else if (written[end] == 'H') {
                text += '\n';
            }
            i = end;
        } else if (written[i] == ']') {
            while (i + 1 < written.size() && written[i] != '\x07' && written[i] != '\x1b') ++i;
            if (written[i] == '\x1b') ++i;
        }
    }
    return text;
}

// Whether what was written shows `what`: as it is, or with the control sequences a system draws with taken out.
bool holds_text(std::string_view written, std::string_view what) {
    return written.contains(what) || (os::is_windows && plain(written).contains(what));
}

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
    std::string name() const { return (at / "bus.sock").generic_string(); }
    xbus::Address address() const { return {"unix", name()}; }    // a stream, which an image's router and a program meet at
    void up() {
        stop = false;
        router = std::make_unique<xbus::Router>(xbus::RouterOptions{.root = "host/test", .listen = {address()}, .permissions = xbus::Permissions::all()});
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
    // What it said of itself, waiting no longer than a moment for more of it.
    std::string errors() {
        std::string all;
        while (const auto chunk = process.read_error_for(2s)) {
            if (!*chunk || (*chunk)->empty()) break;
            all += **chunk;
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

std::shared_ptr<xbus::Node> node_on(const xbus::Address& router) {
    auto node = xbus::Node::connect({.name = "test", .router = router, .telemetry = false});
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
        while (!holds_text(text, what) && std::chrono::steady_clock::now() < until) {
            take(100ms);
            if (stream.ended()) {
                while (const auto chunk = stream.read(0ms)) text += chunk->bytes;
                break;
            }
        }
        return holds_text(text, what);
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
    // What is shown between `before` and the `;` after it, waited for.
    std::string named_after(std::string_view before) {
        const auto until = std::chrono::steady_clock::now() + 15s;
        for (;;) {
            const auto seen = plain(text);
            const auto at = seen.find(before);
            const auto end = at == std::string::npos ? at : seen.find(';', at + before.size());
            if (end != std::string::npos) return seen.substr(at + before.size(), end - at - before.size());
            if (std::chrono::steady_clock::now() >= until) return {};
            take(100ms);
        }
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
    Terminal terminal{bus.name(), copy("openhal.terminal.early")};
    expect(fatal(terminal.ready()));
    std::this_thread::sleep_for(300ms);    // `early` was written before anyone looked
    const auto node = node_on(bus.address());
    Events events{*node};
    auto look = Look::at(*node);
    expect(look.shows("late")) << look.text;
    expect(look.text.contains("early")) << look.text;
    expect(look.type("end\r"));
    expect(look.ends()) << look.text;
    expect(plain(look.text).contains("last end")) << look.text;
    if constexpr (!os::is_windows) expect(look.text.ends_with("last end\r\n")) << look.text;
    const auto told = events.end();
    expect(fatal(told.has_value()));
    expect(*told == Json{{"event", "ended"}, {"status", 0}, {"signalled", false}}) << told->dump();
    expect(eq(terminal.status(), 0));
}};

UTest Provider__TakesWhatIsTypedAndANewSize{"Provider.TakesWhatIsTypedAndANewSize", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), copy("openhal.terminal.sized")};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus.address());
    Events events{*node};
    auto look = Look::at(*node);
    expect(look.shows("up")) << look.text;
    expect(look.shows("now 80x24")) << look.text;

    const auto resized = control(*node, {{"op", "resize"}, {"cols", 100}, {"rows", 30}});
    expect(fatal(resized.has_value())) << resized.error_or("");
    expect(*resized == Json{{"cols", 100}, {"rows", 30}}) << resized->dump();
    expect(look.shows("now 100x30")) << look.text;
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
    Terminal terminal{bus.name(), copy("openhal.terminal.answers")};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus.address());
    auto first = Look::at(*node);
    expect(first.type("one\r"));
    expect(first.shows("got one")) << first.text;
    first.stream.close();
    std::this_thread::sleep_for(200ms);
    expect(terminal.running()) << "leaving does not end the program";
    auto second = Look::at(*node);
    expect(second.shows("got one")) << "what was written is kept: " << second.text;
    expect(second.type("two\r"));
    expect(second.shows("got two")) << second.text;
    expect(second.type("quit\r"));
    expect(second.ends());
    expect(eq(terminal.status(), 3));
}};

UTest Provider__TwoLookAtOnce{"Provider.TwoLookAtOnce", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), copy("openhal.terminal.answers")};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus.address());
    auto a = Look::at(*node);
    auto b = Look::at(*node);
    expect(a.type("from-a\r"));
    expect(a.shows("got from-a") && b.shows("got from-a")) << a.text << b.text;
    expect(b.type("from-b\r"));
    expect(a.shows("got from-b") && b.shows("got from-b")) << a.text << b.text;
    expect(a.type("quit\r"));
    expect(a.ends() && b.ends());
    expect(eq(terminal.status(), 3));
}};

UTest Provider__ASlowLookerHoldsNothingBack{"Provider.ASlowLookerHoldsNothingBack", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    if constexpr (os::is_windows) skip("what a system draws of the program's screen is not what it wrote, byte for byte");
    Bus bus;
    Terminal terminal{bus.name(), copy("openhal.terminal.floods")};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus.address());
    auto slow = Look::at(*node, 4096);    // grants 4 KiB and reads nothing
    auto quick = Look::at(*node);
    expect(quick.type("go\r"));
    expect(quick.shows("DONE", 90s)) << "the program ran on: " << quick.text.size();
    expect(eq(std::ranges::count(quick.text, 'x'), std::ptrdiff_t{200 * 65536})) << "the other was given all";
    const auto until = std::chrono::steady_clock::now() + 10s;
    while (!slow.stream.ended() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(50ms);
    expect(slow.stream.ended()) << "one that takes nothing is let go";
    auto again = Look::at(*node);
    expect(again.shows("DONE")) << "and may join again";
    expect(quick.type("\r"));
    expect(quick.ends() && again.ends());
    expect(eq(terminal.status(), 0));
}};

UTest Provider__OutlivesARouterThatEnds{"Provider.OutlivesARouterThatEnds", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), copy("openhal.terminal.answers")};
    expect(fatal(terminal.ready()));
    std::string said;
    {
        const auto node = node_on(bus.address());
        auto look = Look::at(*node);
        expect(look.type("one\r"));
        said = look.named_after("got one by ");
        expect(fatal(!said.empty())) << look.text;
    }
    bus.down();
    std::this_thread::sleep_for(1500ms);
    expect(terminal.running()) << "the program notices nothing";
    bus.up();
    const auto node = node_on(bus.address());
    Events events{*node};
    auto again = Look::at(*node);
    expect(again.shows("got one")) << again.text;
    expect(again.type("two\r"));
    expect(again.shows("got two")) << again.text;
    expect(again.shows("got two by " + said + ";")) << "the same program: " << again.text;
    expect(again.type("quit\r"));
    expect(again.ends());
    expect(events.end().has_value());
    expect(eq(terminal.status(), 3));
}};

// All that a program wrote reaches whoever looks before the stream ends, however much of it was still on
// its way when the program ended: to one that takes it as it comes, and to one that begins a second later.
UTest Provider__GivesAllOfItsOutputBeforeTheEnd{"Provider.GivesAllOfItsOutputBeforeTheEnd", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), copy("openhal.terminal.lines")};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus.address());
    auto quick = Look::at(*node);
    auto late = Look::at(*node, 1u << 18);
    expect(quick.type("go\r"));
    expect(quick.ends(120s)) << quick.text.size();
    std::this_thread::sleep_for(1s);
    expect(late.ends(120s)) << late.text.size();
    for (const Look* look : {&quick, &late}) {
        const auto text = plain(look->text);
        std::set<int> seen;
        for (auto at = text.find("n="); at != std::string::npos; at = text.find("n=", at + 2)) {
            int number = -1;
            std::from_chars(text.data() + at + 2, text.data() + std::min(at + 7, text.size()), number);
            seen.insert(number);
        }
        seen.erase(-1);
        expect(eq(seen.size(), std::size_t{kLines})) << "every line: " << look->text.size();
        expect(text.contains("LAST")) << text.substr(text.size() - std::min<std::size_t>(text.size(), 200));
        if constexpr (!os::is_windows) expect(look->text.ends_with("LAST\r\n"));
    }
    expect(eq(terminal.status(), 4));
}};

UTest Provider__TellsAProgramsEndToWhoComesAfterIt{"Provider.TellsAProgramsEndToWhoComesAfterIt", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), copy("openhal.terminal.gone")};
    expect(fatal(terminal.ready()));
    std::this_thread::sleep_for(500ms);
    const auto node = node_on(bus.address());
    Events events{*node};
    const auto told = events.end();    // retained at the control's path
    expect(fatal(told.has_value()));
    expect(*told == Json{{"event", "ended"}, {"status", 5}, {"signalled", false}}) << told->dump();
    const auto is = control(*node, {{"op", "describe"}});
    expect(fatal(is.has_value())) << is.error_or("");
    expect((*is)["running"] == false && (*is)["ended"] == Json{{"status", 5}, {"signalled", false}}) << is->dump();
    auto late = Look::at(*node);
    expect(late.ends()) << late.text;
    expect(plain(late.text).contains("gone-already")) << late.text;
    expect(eq(terminal.status(), 5));
}};

UTest Provider__EndsSoonAfterItsProgramWhenNobodyLooks{"Provider.EndsSoonAfterItsProgramWhenNobodyLooks", tag{"terminal"},
                                                       clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    const auto since = std::chrono::steady_clock::now();
    Terminal terminal{bus.name(), copy("openhal.terminal.quits")};
    expect(fatal(terminal.ready()));
    expect(eq(terminal.status(), os::is_windows ? 7 : 128 + 15));
    const auto taken = std::chrono::steady_clock::now() - since;
    expect(taken >= 4s && taken < 15s) << std::chrono::duration_cast<std::chrono::milliseconds>(taken).count();
}};

UTest Provider__ClosingEndsItsProgram{"Provider.ClosingEndsItsProgram", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    Terminal terminal{bus.name(), copy("openhal.terminal.waits")};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus.address());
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
    Terminal terminal{(bus.at / "nobody.sock").generic_string(), copy("openhal.terminal.touches", {marker.string()})};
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
    Terminal nowhere{bus.name(), copy("openhal.terminal.nothing"), {"--cwd", "/no/such/directory"}};
    expect(eq(nowhere.status(), 127));
    Terminal odd{bus.name(), copy("openhal.terminal.nothing"), {"--size", "0x3"}};
    expect(eq(odd.status(), 2));
    const auto node = node_on(bus.address());
    const auto offered = node->resolve("device/terminal/**");
    expect(fatal(offered.has_value()));
    expect(offered->empty()) << "nothing is offered of what did not start";
}};

// The arguments reach the program as they were given, whatever the system's own form of them.
UTest Provider__GivesItsProgramItsArgumentsAsUtf8{"Provider.GivesItsProgramItsArgumentsAsUtf8", tag{"terminal"},
                                                  clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus bus;
    const std::string word = "h\u00e9llo-\u6f22\u5b57";
    // The system's own command line reads them there: the C library of a copy of this program would not.
    const auto program = os::is_windows ? std::vector<std::string>{"cmd", "/d", "/c", "echo", word}
                                        : copy("openhal.terminal.says", {word});
    Terminal terminal{bus.name(), program};
    expect(fatal(terminal.ready()));
    const auto node = node_on(bus.address());
    auto look = Look::at(*node);
    expect(look.shows(word)) << look.text;
    expect(look.ends());
    expect(eq(terminal.status(), 0));
}};

// The bus may be an ok image's, as a manager's of runs is: the program reaches its socket.
UTest Provider__IsReachedThroughARouterThatIsAnImage{"Provider.IsReachedThroughARouterThatIsAnImage", tag{"terminal"},
                                                     clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    const auto* images = std::getenv("OPENHAL_TERMINAL_IMAGES");
    if (!images) skip("no images of these programs were built for this run");
    Bus bus;    // its directory; its own router listens elsewhere in it
    const auto at = (bus.at / "image.sock").generic_string();
    os::process::spawn_options options;
    const auto* loader = std::getenv("OPENHAL_TERMINAL_OKRUN");
    options.program = loader ? loader : "okrun";
    options.args = {(std::filesystem::path(images) / "program_test.oke").string(), "--mtest-child", "openhal.terminal.routes", at};
    options.out = os::process::stdio::pipe;
    options.bound_lifetime = true;
    auto router = os::process::process::spawn(options);
    expect(fatal(router.has_value()));
    std::string said;
    const auto until = std::chrono::steady_clock::now() + 60s;
    while (!said.contains("listening") && std::chrono::steady_clock::now() < until) {
        const auto chunk = router->read_output_for(100ms);
        if (!chunk || (*chunk && (*chunk)->empty())) break;
        if (*chunk) said += **chunk;
    }
    if (!said.contains("listening")) said += router->read_error_for(1s).value_or(std::nullopt).value_or("");
    expect(fatal(said.contains("listening"))) << said;

    Terminal terminal{at, copy("openhal.terminal.answers")};
    const bool ready = terminal.ready();
    expect(fatal(ready)) << (ready ? std::string() : terminal.errors());
    const auto node = node_on({"local", at});
    auto look = Look::at(*node);
    expect(look.type("one\r"));
    expect(look.shows("got one")) << look.text;
    expect(look.type("quit\r"));
    expect(look.ends());
    expect(eq(terminal.status(), 3));
}};

// ── the looking side (openhal.terminal.pty.bus) ──

namespace {

namespace looking = openhal::terminal::pty::bus;

// What a session was told: its output and its program's end.
struct Told {
    std::mutex                                 lock;
    std::condition_variable                    changed;
    std::string                                written;
    std::optional<openhal::terminal::Status>   ended;

    openhal::terminal::pty::Output output() {
        return [this](std::span<const std::byte> bytes) {
            const std::scoped_lock held{lock};
            written.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            changed.notify_all();
        };
    }
    openhal::terminal::pty::Ended end() {
        return [this](openhal::terminal::Status status) {
            const std::scoped_lock held{lock};
            ended = status;
            changed.notify_all();
        };
    }
    bool shows(std::string_view what) {
        std::unique_lock held{lock};
        return changed.wait_for(held, 30s, [&] { return holds_text(written, what); });
    }
    std::optional<openhal::terminal::Status> status() {
        std::unique_lock held{lock};
        changed.wait_for(held, 30s, [&] { return ended.has_value(); });
        return ended;
    }
};

bool type(openhal::terminal::pty::Session& session, std::string_view text) { return session.type(std::as_bytes(std::span(text))); }

looking::At at_of(const Bus& bus) { return {.router = bus.name(), .path = std::string(kPath)}; }

openhal::terminal::Program program_of(std::string_view child) { return {.argv = copy(child), .env = {}, .cwd = {}}; }

}  // namespace

UTest Looking__StartsAProgramAndSeesIt{"Looking.StartsAProgramAndSeesIt", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus  bus;
    Told told;
    auto session = looking::start(at_of(bus), built(), program_of("openhal.terminal.answers"), {80, 24}, told.output(), told.end());
    expect(fatal(session.has_value())) << session.error_or("");
    expect((*session)->resize({100, 30}));
    expect(type(**session, "one\r"));
    expect(told.shows("got one by ")) << told.written;
    expect(type(**session, "quit\r"));
    const auto status = told.status();
    expect(fatal(status.has_value())) << told.written;
    expect(eq(status->code, 3));
}};

UTest Looking__IsLeftAndJoinsAgainWhenTheRouterIsStartedAnew{"Looking.IsLeftAndJoinsAgainWhenTheRouterIsStartedAnew", tag{"terminal"},
                                                             clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus  bus;
    Told before;
    {
        auto session = looking::start(at_of(bus), built(), program_of("openhal.terminal.answers"), {80, 24}, before.output(), before.end());
        expect(fatal(session.has_value())) << session.error_or("");
        expect(type(**session, "one\r"));
        expect(before.shows("got one by ")) << before.written;
        (*session)->leave();
    }
    expect(!before.ended) << "left, not ended";
    // As an application closed and opened again: its router goes and comes back under the same name.
    bus.down();
    bus.up();
    Told after;
    auto joined = looking::join(at_of(bus), {80, 24}, after.output(), after.end());
    expect(fatal(joined.has_value())) << joined.error_or("");
    expect(after.shows("got one by ")) << "what was kept: " << after.written;
    expect(type(**joined, "two\r"));
    expect(after.shows("got two by ")) << after.written;
    expect(type(**joined, "quit\r"));
    const auto status = after.status();
    expect(fatal(status.has_value())) << after.written;
    expect(eq(status->code, 3));
}};

UTest Looking__EndingTheSessionEndsItsProgram{"Looking.EndingTheSessionEndsItsProgram", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus  bus;
    Told told;
    {
        auto session = looking::start(at_of(bus), built(), program_of("openhal.terminal.sized"), {80, 24}, told.output(), told.end());
        expect(fatal(session.has_value())) << session.error_or("");
        expect(told.shows("up")) << told.written;
    }
    expect(told.ended.has_value()) << "told before the session is gone";
}};

UTest Looking__SaysWhyNothingIsStarted{"Looking.SaysWhyNothingIsStarted", tag{"terminal"}, clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    Bus  bus;
    Told told;
    const auto none = looking::start(at_of(bus), built(), {.argv = {"/no/such/program"}, .env = {}, .cwd = {}}, {80, 24}, told.output(), told.end());
    expect(!none.has_value());
    expect(!none.error_or("").empty()) << "with the maker's words";
}};

// An ok image's `run` is openhal-terminal's: the maker and the router are given (elsewhere they are not read).
UTest Looking__AnImagesSessionIsMadeByTheGivenMaker{"Looking.AnImagesSessionIsMadeByTheGivenMaker", tag{"terminal"},
                                                    clause{"HAL-TERMINAL-PROGRAM"}, [] {
    need_terminals();
    if (!std::filesystem::exists("/bin/sh")) skip("written for a POSIX shell");
    Bus bus;
    openhal::terminal::pty::given({.maker = built(), .router = bus.name()});
    Told told;
    auto session = openhal::terminal::pty::run({.argv = {"/bin/sh", "-c", "read a; echo got \"$a\"; read b; exit 3"}, .env = {}, .cwd = {}},
                                               {80, 24}, told.output(), told.end());
    expect(fatal(session.has_value())) << session.error_or("");
    expect(type(**session, "one\r"));
    expect(told.shows("got one")) << told.written;
    expect(type(**session, "quit\r"));
    const auto status = told.status();
    expect(fatal(status.has_value())) << told.written;
    expect(eq(status->code, 3));
}};
