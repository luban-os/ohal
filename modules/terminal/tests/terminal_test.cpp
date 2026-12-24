// openhal.terminal as a library: openhal's check of terminals, and what the check cannot say in every system's
// words. The programs on the terminals are copies of this one (mtest's children), so they are the same on every
// system. Skipped where no program can be put on a terminal.
import std;
import mcpplibs.mtest;
import mcpplibs.os.platform;
import mcpplibs.os.process;
import mcpplibs.os.terminal;
import openhal.conformance;
import openhal.conformance.terminal;
import openhal.terminal;
import openhal.terminal.pty;

using namespace mcpplibs::mtest;
using namespace std::chrono_literals;
namespace os = mcpplibs::os;
namespace terminal = openhal::terminal;

namespace {

void say(std::string_view line) { std::cout << line << '\n' << std::flush; }

// A line as it was typed, without what ends it.
std::optional<std::string> heard() {
    std::string line;
    if (!std::getline(std::cin, line)) return std::nullopt;
    if (line.ends_with('\r')) line.pop_back();
    return line;
}

// openhal's program (openhal.conformance.terminal).
const child answers {"openhal.terminal.answers", [](std::vector<std::string>) {
    using os::terminal::stream;
    say("ready");
    while (const auto line = heard()) {
        if (*line == "tty") {
            if (os::terminal::interactive(stream::in) && os::terminal::interactive(stream::out) && os::terminal::interactive(stream::err))
                say("controlling");
        } else if (*line == "size") {
            if (const auto size = os::terminal::size()) say(std::format("{} {}", size->rows, size->columns));
        } else if (*line == "quit") {
            return 3;
        } else {
            say("got " + *line);
        }
    }
    return 1;
}};

const child greets {"openhal.terminal.greets", [](std::vector<std::string>) {
    const auto* greeting = std::getenv("GREETING");
    say(std::format("{} in {}", greeting ? greeting : "nothing", std::filesystem::current_path().filename().string()));
    // Ended by a signal where there are signals (15, the request to end), else with a status of its own.
    if constexpr (!os::is_windows) std::raise(15);
    return 7;
}};

const child counts {"openhal.terminal.counts", [](std::vector<std::string>) {
    for (int i = 0; i < 20000; ++i) std::cout << "line " << i << '\n';
    std::cout << std::flush;
    return 0;
}};

const child asks {"openhal.terminal.asks", [](std::vector<std::string>) {
    std::cout << "before \x1b[6n\x1b]11;?\x07\x1b[c after" << std::flush;
    return 0;
}};

const child holds {"openhal.terminal.holds", [](std::vector<std::string>) {
    // It goes on through a hang-up (signal 1), where that is a signal; a closing console ends any program.
    if constexpr (!os::is_windows) std::signal(1, [](int) {});
    say("held");
    for (;;) std::this_thread::sleep_for(1s);
    return 0;
}};

const child beats {"openhal.terminal.beats", [](std::vector<std::string> args) {
    for (;;) {
        std::ofstream(args.at(0), std::ios::app) << '.';
        std::this_thread::sleep_for(20ms);
    }
    return 0;
}};

// Starts another on its terminal, and waits.
const child starts {"openhal.terminal.starts", [](std::vector<std::string> args) {
    const auto command = child_command("openhal.terminal.beats", args);
    os::process::spawn_options options;
    options.program = command.front();
    options.args = {command.begin() + 1, command.end()};
    options.out = options.err = os::process::stdio::inherit;
    const auto other = os::process::process::spawn(options);
    if (!other) return 1;
    say("started");
    std::this_thread::sleep_for(1h);
    return 0;
}};

const child echoes {"openhal.terminal.echoes", [](std::vector<std::string>) {
    say("up");
    if (const auto line = heard()) {
        std::string hex;
        for (const unsigned char byte : *line) hex += std::format("{:02x}", byte);
        say("hex=" + hex);
        say("said=" + *line);
    }
    return 0;
}};

terminal::Program program(std::vector<std::string> argv) { return {.argv = std::move(argv), .env = {}, .cwd = {}}; }
terminal::Program copy(std::string_view name, const std::vector<std::string>& args = {}) { return program(child_command(name, args)); }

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

std::unique_ptr<terminal::Provider> provider_or_skip() {
    auto provider = terminal::pty::make_provider();
    const auto opened = provider->open({80, 24});
    if (!opened) skip(opened.error());
    (void)provider->close(*opened);
    return provider;
}

class Looker : public terminal::Viewer {
public:
    void output(std::span<const std::byte> written) override {
        const std::scoped_lock held{lock_};
        for (const auto b : written) text_ += static_cast<char>(b);
        told_.notify_all();
    }
    void ended(terminal::Status status) override {
        const std::scoped_lock held{lock_};
        status_ = status;
        told_.notify_all();
    }
    std::optional<terminal::Status> end(std::chrono::seconds patience = 30s) {
        std::unique_lock held{lock_};
        told_.wait_for(held, patience, [&] { return status_.has_value(); });
        return status_;
    }
    bool says(std::string_view what) {
        std::unique_lock held{lock_};
        return told_.wait_for(held, 30s, [&] { return holds_text(text_, what); });
    }
    std::string text() {
        const std::scoped_lock held{lock_};
        return text_;
    }

private:
    std::mutex                      lock_;
    std::condition_variable         told_;
    std::string                     text_;
    std::optional<terminal::Status> status_;
};

// A terminal with `asked` started on it, looked at from before its start. The looker is told until the provider
// is gone, so it outlives it.
struct Started {
    Looker looker;
    std::unique_ptr<terminal::Provider> provider { provider_or_skip() };
    std::uint32_t number { 0 };

    explicit Started(const terminal::Program& asked) {
        number = *provider->open({80, 24});
        expect(provider->join(number, looker).has_value());
        const auto started = provider->start(number, asked);
        expect(fatal(started.has_value())) << started.error_or("");
    }
    bool type(std::string_view typed) { return provider->type(number, std::as_bytes(std::span(typed))).has_value(); }
};

}  // namespace

UTest Terminal__ItHoldsOpenhalsCheck{"Terminal.ItHoldsOpenhalsCheck", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    const auto provider = provider_or_skip();
    openhal::conformance::TerminalHarness harness{*provider, copy("openhal.terminal.answers")};
    const auto report = openhal::conformance::check_terminal(harness);
    expect(report.ok()) << std::ranges::to<std::string>(std::views::join_with(report.failed, std::string_view("; ")));
    expect(eq(report.held, 27)) << "every clause of the check was reached";
}};

// The loader of ok images: the one a run names, else `okrun` as found on the path.
std::string loader() {
    const auto* named = std::getenv("OPENHAL_TERMINAL_OKRUN");
    return named ? named : "okrun";
}

// The same, with the program an ok image, which a loader starts.
UTest Terminal__AnOkImageIsStartedByOkrun{"Terminal.AnOkImageIsStartedByOkrun", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    const auto* images = std::getenv("OPENHAL_TERMINAL_IMAGES");
    if (!images) skip("no images of these programs were built for this run");
    const auto provider = provider_or_skip();
    const auto image = (std::filesystem::path(images) / "terminal_test.oke").string();
    openhal::conformance::TerminalHarness harness{
        *provider, program({loader(), image, "--mtest-child", "openhal.terminal.answers"}), 60s};
    const auto report = openhal::conformance::check_terminal(harness);
    expect(report.ok()) << std::ranges::to<std::string>(std::views::join_with(report.failed, std::string_view("; ")));
    expect(eq(report.held, 27)) << "every clause of the check was reached";
}};

UTest Terminal__AProgramIsStartedAsAsked{"Terminal.AProgramIsStartedAsAsked", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    const auto where = temp_dir() / "where";
    std::filesystem::create_directories(where);
    auto asked = copy("openhal.terminal.greets");
    asked.env = {{"GREETING", "hello"}};
    asked.cwd = where.string();
    Started on{asked};
    const auto ended = on.looker.end();
    expect(fatal(ended.has_value()));
    if constexpr (os::is_windows) expect(!ended->signalled && ended->code == 7) << ended->code;
    else expect(ended->signalled && ended->code == 15) << ended->code;
    expect(on.looker.says("hello in where")) << on.looker.text();
    auto nowhere = copy("openhal.terminal.greets");
    nowhere.cwd = "/no/such/directory";
    const auto refused = on.provider->start(on.number, nowhere);
    expect(!refused && refused.error().contains("cannot be started")) << refused.error_or("started");
    expect(on.provider->describe(on.number)->ended.has_value()) << "a start that failed leaves what was";
}};

UTest Terminal__WhoeverJoinsIsGivenWhatWasWrittenLast{"Terminal.WhoeverJoinsIsGivenWhatWasWrittenLast", tag{"terminal"},
                                                      clause{"HAL-TERMINAL"}, [] {
    Looker late;
    Started on{copy("openhal.terminal.counts")};
    expect(fatal(on.looker.end(120s).has_value()));
    expect(on.provider->join(on.number, late).has_value());
    const auto text = late.text();
    expect(text.size() <= 2 * terminal::kKept + 4096) << text.size();
    expect(plain(text).contains("line 19999")) << text.size();
    expect(plain(on.looker.text()).contains("line 0\n"));
    if constexpr (!os::is_windows) {    // where what is written is what the program wrote
        expect(text.size() >= terminal::kKept) << text.size();
        expect(text.ends_with("line 19999\r\n"));
        expect(on.looker.text().contains("line 0\r\n") && on.looker.text().ends_with("line 19999\r\n"));
    }
}};

UTest Terminal__WhoeverJoinsLaterIsAskedNothing{"Terminal.WhoeverJoinsLaterIsAskedNothing", tag{"terminal"},
                                                clause{"HAL-TERMINAL"}, [] {
    Looker late;
    Started on{copy("openhal.terminal.asks")};
    expect(fatal(on.looker.end().has_value()));
    expect(on.provider->join(on.number, late).has_value());
    const auto text = late.text();
    expect(plain(text).contains("before") && plain(text).contains("after")) << text.size();
    for (const std::string_view question : {"\x1b[6n", "\x1b]11;?", "\x1b[c"}) expect(!text.contains(question)) << text.size();
    if constexpr (!os::is_windows) {
        expect(on.looker.text() == "before \x1b[6n\x1b]11;?\x07\x1b[c after") << on.looker.text().size();
        expect(text == "before  after") << text.size();
    }
}};

UTest Terminal__ClosingEndsAProgramThatWillNot{"Terminal.ClosingEndsAProgramThatWillNot", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    Started on{copy("openhal.terminal.holds")};
    expect(fatal(on.looker.says("held"))) << on.looker.text();
    const auto since = std::chrono::steady_clock::now();
    expect(on.provider->close(on.number).has_value());
    expect(std::chrono::steady_clock::now() - since < 8s);
    const auto ended = on.looker.end();
    expect(ended && ended->signalled);
}};

UTest Terminal__ClosingEndsEveryProgramOnIt{"Terminal.ClosingEndsEveryProgramOnIt", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    const auto beat = temp_dir() / "beat";
    const auto size = [&] {
        std::error_code none;
        const auto found = std::filesystem::file_size(beat, none);
        return none ? std::uintmax_t{0} : found;
    };
    Started on{copy("openhal.terminal.starts", {beat.string()})};
    expect(fatal(on.looker.says("started"))) << on.looker.text();
    for (int i = 0; i < 1000 && size() == 0; ++i) std::this_thread::sleep_for(10ms);
    expect(fatal(size() > 0)) << "the other one runs";
    expect(on.provider->close(on.number).has_value());
    std::this_thread::sleep_for(500ms);
    const auto closed = size();
    std::this_thread::sleep_for(500ms);
    expect(eq(size(), closed)) << "the other one has ended too";
}};

UTest Terminal__ItsProgramHasUtf8BothWays{"Terminal.ItsProgramHasUtf8BothWays", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    const std::string typed = "h\u00e9llo \u2713 \u6f22\u5b57";
    std::string hex;
    for (const unsigned char byte : typed) hex += std::format("{:02x}", byte);
    Started on{copy("openhal.terminal.echoes")};
    expect(fatal(on.looker.says("up"))) << on.looker.text();
    expect(on.type(typed + "\r"));
    expect(on.looker.says("hex=" + hex)) << "the program is given the bytes typed: " << on.looker.text();
    expect(on.looker.says("said=" + typed)) << "and what it writes of them is shown: " << on.looker.text();
    expect(on.looker.end().has_value());
}};

// Where a console has a code page, it is UTF-8 before the program runs.
UTest Terminal__ItsConsoleIsInUtf8{"Terminal.ItsConsoleIsInUtf8", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    if constexpr (!os::is_windows) skip("a console with a code page is asked");
    Started on{program({"cmd", "/d", "/c", "chcp"})};
    expect(on.looker.says("65001")) << on.looker.text();
    const auto ended = on.looker.end();
    expect(ended && ended->code == 0 && !ended->signalled);
}};
