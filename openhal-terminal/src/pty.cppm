// openhal.terminal.pty: virtual terminals (openhal 0.6 §10) on the system's pseudo-terminals. A terminal
// keeps what was written last and its program, whoever looks or does not.
export module openhal.terminal.pty;

import std;
import openhal.terminal;

export namespace openhal::terminal::pty {

// A provider of virtual terminals. Its terminals and their programs end with it.
std::unique_ptr<Provider> make_provider();

}  // namespace openhal::terminal::pty

module :private;

import openhal.terminal.pty.session;

namespace openhal::terminal::pty {

namespace {

class Terminals final : public Provider {
public:
    ~Terminals() override {
        std::vector<std::uint32_t> open;
        {
            const std::scoped_lock held{lock_};
            for (const auto& [number, terminal] : terminals_) open.push_back(number);
        }
        for (const auto number : open) (void)close(number);
    }

    std::expected<std::uint32_t, std::string> open(Size size) override {
        if (!unavailable().empty()) return std::unexpected(std::string(unavailable()));
        if (size.cols == 0 || size.rows == 0) return std::unexpected("a terminal has columns and rows");
        const std::scoped_lock held{lock_};
        auto terminal = std::make_shared<Terminal>();
        terminal->size = size;
        terminals_[++made_] = std::move(terminal);
        return made_;
    }

    std::expected<void, std::string> resize(std::uint32_t number, Size size) override {
        if (size.cols == 0 || size.rows == 0) return std::unexpected("a terminal has columns and rows");
        std::shared_ptr<Session> session;
        {
            const std::scoped_lock held{lock_};
            const auto terminal = find(number);
            if (!terminal) return std::unexpected(none(number));
            terminal->size = size;
            session = terminal->session;
        }
        if (session) session->resize(size);
        return {};
    }

    std::expected<void, std::string> start(std::uint32_t number, const Program& program) override {
        std::shared_ptr<Terminal> terminal;
        std::shared_ptr<Session>  old;
        std::optional<Status>     before;
        Size                      size;
        {
            const std::scoped_lock held{lock_};
            terminal = find(number);
            if (!terminal) return std::unexpected(none(number));
            if (terminal->running) return std::unexpected("a program runs on this terminal");
            terminal->running = true;    // taken: no other start gets past
            old = std::move(terminal->session);
            before = std::exchange(terminal->ended, std::nullopt);
            size = terminal->size;
        }
        old.reset();
        auto session = run(
            program, size, [this, terminal](std::span<const std::byte> written) { wrote(*terminal, written); },
            [this, terminal](Status status) { finished(*terminal, status); });
        const std::scoped_lock held{lock_};
        if (!session) {
            terminal->running = false;
            terminal->ended = before;
            return std::unexpected(session.error());
        }
        terminal->session = std::move(*session);
        return {};
    }

    std::expected<Description, std::string> describe(std::uint32_t number) override {
        const std::scoped_lock held{lock_};
        const auto terminal = find(number);
        if (!terminal) return std::unexpected(none(number));
        return Description{number, Kind::virtual_terminal, terminal->size, terminal->running, terminal->ended};
    }

    std::expected<void, std::string> join(std::uint32_t number, Viewer& viewer) override {
        const std::scoped_lock held{lock_};    // nothing is written between what is kept and what follows
        const auto terminal = find(number);
        if (!terminal) return std::unexpected(none(number));
        if (!terminal->kept.empty()) viewer.output(std::as_bytes(std::span(terminal->kept)));
        if (terminal->ended) viewer.ended(*terminal->ended);
        terminal->viewers.push_back(&viewer);
        return {};
    }

    void leave(std::uint32_t number, Viewer& viewer) override {
        const std::scoped_lock held{lock_};
        if (const auto terminal = find(number)) std::erase(terminal->viewers, &viewer);
    }

    std::expected<void, std::string> type(std::uint32_t number, std::span<const std::byte> typed) override {
        std::shared_ptr<Session> session;
        {
            const std::scoped_lock held{lock_};
            const auto terminal = find(number);
            if (!terminal) return std::unexpected(none(number));
            if (terminal->running) session = terminal->session;
        }
        if (!session || !session->type(typed)) return std::unexpected("no program takes what is typed");
        return {};
    }

    std::expected<void, std::string> close(std::uint32_t number) override {
        std::shared_ptr<Terminal> terminal;
        std::shared_ptr<Session>  session;
        {
            const std::scoped_lock held{lock_};
            terminal = find(number);
            if (!terminal) return std::unexpected(none(number));
            terminals_.erase(number);
            session = std::move(terminal->session);
        }
        session.reset();    // its end is told to whoever still looks
        return {};
    }

private:
    struct Terminal {
        Size                     size;
        std::shared_ptr<Session> session;
        std::string              kept;
        std::vector<Viewer*>     viewers;
        bool                     running { false };
        std::optional<Status>    ended;
    };

    std::shared_ptr<Terminal> find(std::uint32_t number) const {
        const auto found = terminals_.find(number);
        return found == terminals_.end() ? nullptr : found->second;
    }
    static std::string none(std::uint32_t number) { return std::format("there is no terminal {}", number); }

    void wrote(Terminal& terminal, std::span<const std::byte> written) {
        const std::scoped_lock held{lock_};
        terminal.kept.append(reinterpret_cast<const char*>(written.data()), written.size());
        if (terminal.kept.size() > 2 * kKept) terminal.kept.erase(0, terminal.kept.size() - kKept);
        for (auto* viewer : terminal.viewers) viewer->output(written);
    }
    void finished(Terminal& terminal, Status status) {
        const std::scoped_lock held{lock_};
        terminal.running = false;
        terminal.ended = status;
        for (auto* viewer : terminal.viewers) viewer->ended(status);
    }

    std::mutex                                         lock_;
    std::uint32_t                                      made_ { 0 };
    std::map<std::uint32_t, std::shared_ptr<Terminal>> terminals_;
};

}  // namespace

std::unique_ptr<Provider> make_provider() { return std::make_unique<Terminals>(); }

}  // namespace openhal::terminal::pty
