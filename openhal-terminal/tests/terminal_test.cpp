// openhal-terminal: openhal's check of terminals, with a shell as its program, and what the check cannot
// say in every system's words. Skipped where no program can be put on a terminal.
import std;
import mcpplibs.mtest;
import openhal.conformance;
import openhal.conformance.terminal;
import openhal.terminal;
import openhal.terminal.pty;

using namespace mcpplibs::mtest;
namespace terminal = openhal::terminal;

namespace {

terminal::Program shell(std::string script) { return {.argv = {"sh", "-c", std::move(script)}, .env = {}, .cwd = {}}; }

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
    }
    void ended(terminal::Status status) override {
        const std::scoped_lock held{lock_};
        status_ = status;
        told_.notify_all();
    }
    std::optional<terminal::Status> end() {
        std::unique_lock held{lock_};
        told_.wait_for(held, std::chrono::seconds(10), [&] { return status_.has_value(); });
        return status_;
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

}  // namespace

UTest Terminal__ItHoldsOpenhalsCheck{"Terminal.ItHoldsOpenhalsCheck", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    const auto provider = provider_or_skip();
    openhal::conformance::TerminalHarness harness{*provider, shell(
        "echo ready; while IFS= read -r line; do case \"$line\" in "
        "tty) test -t 0 && test -t 1 && test -t 2 && echo controlling >/dev/tty ;; "
        "size) stty size ;; quit) exit 3 ;; *) echo \"got $line\" ;; esac; done")};
    const auto report = openhal::conformance::check_terminal(harness);
    expect(report.ok()) << std::ranges::to<std::string>(std::views::join_with(report.failed, std::string_view("; ")));
    expect(eq(report.held, 27)) << "every clause of the check was reached";
}};

UTest Terminal__AProgramIsStartedAsAsked{"Terminal.AProgramIsStartedAsAsked", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    const auto provider = provider_or_skip();
    const auto n = *provider->open({80, 24});
    Looker looker;
    expect(provider->join(n, looker).has_value());
    auto program = shell("echo \"$GREETING in $PWD\"; kill -TERM $$");
    program.env = {{"GREETING", "hello"}};
    program.cwd = "/";
    expect(fatal(provider->start(n, program).has_value()));
    const auto ended = looker.end();
    expect(fatal(ended.has_value()));
    expect(ended->signalled && ended->code == 15);
    expect(looker.text().contains("hello in /")) << looker.text();
    auto nowhere = shell("true");
    nowhere.cwd = "/no/such/directory";
    const auto refused = provider->start(n, nowhere);
    expect(!refused && refused.error().contains("cannot be started")) << refused.error_or("started");
    expect(provider->describe(n)->ended.has_value()) << "a start that failed leaves what was";
}};

UTest Terminal__WhoeverJoinsIsGivenWhatWasWrittenLast{"Terminal.WhoeverJoinsIsGivenWhatWasWrittenLast", tag{"terminal"},
                                                      clause{"HAL-TERMINAL"}, [] {
    const auto provider = provider_or_skip();
    const auto n = *provider->open({80, 24});
    Looker watching, late;
    expect(provider->join(n, watching).has_value());
    expect(fatal(provider->start(n, shell("i=0; while [ $i -lt 20000 ]; do echo line $i; i=$((i+1)); done")).has_value()));
    expect(fatal(watching.end().has_value()));
    expect(provider->join(n, late).has_value());
    const auto text = late.text();
    expect(text.size() >= terminal::kKept && text.size() <= 2 * terminal::kKept) << text.size();
    expect(text.ends_with("line 19999\r\n"));
    expect(watching.text().contains("line 0\r\n") && watching.text().ends_with("line 19999\r\n"));
}};

UTest Terminal__WhoeverJoinsLaterIsAskedNothing{"Terminal.WhoeverJoinsLaterIsAskedNothing", tag{"terminal"},
                                                clause{"HAL-TERMINAL"}, [] {
    const auto provider = provider_or_skip();
    const auto n = *provider->open({80, 24});
    Looker watching, late;
    expect(provider->join(n, watching).has_value());
    expect(fatal(provider->start(n, shell("printf 'before \\033[6n\\033]11;?\\007\\033[c after'")).has_value()));
    expect(fatal(watching.end().has_value()));
    expect(provider->join(n, late).has_value());
    expect(watching.text() == "before \x1b[6n\x1b]11;?\x07\x1b[c after") << watching.text().size();
    expect(late.text() == "before  after") << late.text().size();
}};

UTest Terminal__ClosingEndsAProgramThatWillNot{"Terminal.ClosingEndsAProgramThatWillNot", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    const auto provider = provider_or_skip();
    const auto n = *provider->open({80, 24});
    Looker looker;
    expect(provider->join(n, looker).has_value());
    expect(fatal(provider->start(n, shell("trap '' HUP; echo held; while :; do sleep 1; done")).has_value()));
    for (int i = 0; i < 1000 && !looker.text().contains("held"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const auto since = std::chrono::steady_clock::now();
    expect(provider->close(n).has_value());
    expect(std::chrono::steady_clock::now() - since < std::chrono::seconds(5));
    const auto ended = looker.end();
    expect(ended && ended->signalled);
}};
