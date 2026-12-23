// A program on a pseudo-terminal of Linux or macOS. Two threads for each: one waits for the program, one
// for what it writes; both sleep until there is something.
module;

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

extern char** environ;

module openhal.terminal.pty.session;

import std;
import openhal.terminal;

namespace openhal::terminal::pty {

namespace {

constexpr std::chrono::milliseconds kHangUp { 1000 };    // what a program is given to end, hung up
constexpr std::chrono::milliseconds kTail { 200 };       // what is read after it ended, at most
constexpr int kWriteWait = 1000;                         // a program that reads nothing for this long takes none

std::string said(std::string_view what) { return std::format("{}: {}", what, std::strerror(errno)); }

struct Descriptor {
    int fd { -1 };
    Descriptor() = default;
    explicit Descriptor(int from) : fd(from) {}
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    ~Descriptor() { reset(); }
    void reset(int with = -1) {
        if (fd >= 0) ::close(fd);
        fd = with;
    }
};

bool pipe_of(Descriptor& read, Descriptor& write) {
    int ends[2];
    if (::pipe(ends) != 0) return false;
    for (const int end : ends) ::fcntl(end, F_SETFD, FD_CLOEXEC);
    read.reset(ends[0]);
    write.reset(ends[1]);
    return true;
}

bool sized(int fd, Size size) {
    winsize window {};
    window.ws_col = size.cols;
    window.ws_row = size.rows;
    return ::ioctl(fd, TIOCSWINSZ, &window) == 0;
}

// The environment of the program: this one's, then what is asked over it.
std::vector<std::string> environment(const Program& program) {
    std::map<std::string, std::string> variables;
    for (char** entry = environ; entry && *entry; ++entry) {
        const std::string_view text = *entry;
        const auto equals = text.find('=', 1);
        if (equals != std::string_view::npos) variables[std::string(text.substr(0, equals))] = text.substr(equals + 1);
    }
    variables.try_emplace("TERM", "xterm-256color");
    for (const auto& [name, value] : program.env) variables[name] = value;
    std::vector<std::string> entries;
    for (const auto& [name, value] : variables) entries.push_back(name + "=" + value);
    return entries;
}

bool runnable(const std::string& file) {
    struct stat information {};
    return ::stat(file.c_str(), &information) == 0 && S_ISREG(information.st_mode) && ::access(file.c_str(), X_OK) == 0;
}

// The file a program's name stands for: itself when it has a directory, else the first on PATH.
std::optional<std::string> file_of(const Program& program) {
    const std::string& name = program.argv.front();
    if (name.contains('/')) {
        const std::string from = name.starts_with('/') || program.cwd.empty() ? name : program.cwd + "/" + name;
        return runnable(from) ? std::optional(name) : std::nullopt;
    }
    std::string path = "/usr/bin:/bin";
    if (const auto* set = std::getenv("PATH")) path = set;
    for (const auto& [variable, value] : program.env)
        if (variable == "PATH") path = value;
    for (const auto part : std::views::split(path, ':')) {
        const std::string directory(part.begin(), part.end());
        const std::string file = (directory.empty() ? std::string(".") : directory) + "/" + name;
        if (runnable(file)) return file;
    }
    return std::nullopt;
}

// Between fork and exec: only what may be done there. The number of what failed goes to `report`.
[[noreturn]] void become(const char* terminal, const char* directory, const char* file, char* const* argv, char* const* envp,
                         int report, long descriptors) {
    const auto fail = [&] {
        const int why = errno;
        (void)!::write(report, &why, sizeof why);
        ::_exit(127);
    };
    if (::setsid() < 0) fail();
    const int slave = ::open(terminal, O_RDWR);
    if (slave < 0) fail();
    (void)::ioctl(slave, TIOCSCTTY, 0);    // where opening it has not made it the controlling one
    for (int standard = 0; standard < 3; ++standard)
        if (::dup2(slave, standard) < 0) fail();
    for (int fd = 3; fd < descriptors; ++fd) ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    for (const int signal : {SIGINT, SIGQUIT, SIGTERM, SIGHUP, SIGPIPE, SIGCHLD, SIGTSTP, SIGTTIN, SIGTTOU}) ::signal(signal, SIG_DFL);
    sigset_t nothing;
    sigemptyset(&nothing);    // a macro on macOS
    ::sigprocmask(SIG_SETMASK, &nothing, nullptr);
    if (*directory && ::chdir(directory) != 0) fail();
    ::execve(file, argv, envp);
    fail();
    ::_exit(127);
}

class Running final : public Session {
public:
    Running(Output output, Ended ended) : output_(std::move(output)), ended_(std::move(ended)) {}

    std::expected<void, std::string> start(const Program& program, Size size) {
        const auto file = file_of(program);
        if (!file) return std::unexpected(std::format("`{}` is not a program", program.argv.front()));

        master_.reset(::posix_openpt(O_RDWR | O_NOCTTY));
        if (master_.fd < 0 || ::grantpt(master_.fd) != 0 || ::unlockpt(master_.fd) != 0) return std::unexpected(said("no terminal can be made"));
        ::fcntl(master_.fd, F_SETFD, FD_CLOEXEC);
        std::string terminal;
        {
            static std::mutex naming;    // ptsname answers in memory of its own
            const std::scoped_lock held{naming};
            const char* name = ::ptsname(master_.fd);
            if (!name) return std::unexpected(said("no terminal can be made"));
            terminal = name;
        }
        // The program's side is held until the program has it: macOS sets no size while nobody has that side.
        const Descriptor side {::open(terminal.c_str(), O_RDWR | O_NOCTTY | O_CLOEXEC)};
        if (side.fd < 0 || !sized(side.fd, size)) return std::unexpected(said("the terminal takes no size"));

        // Everything the new program's side needs is made before the fork.
        std::vector<std::string> arguments = program.argv, variables = environment(program);
        std::vector<char*> argv, envp;
        for (auto& a : arguments) argv.push_back(a.data());
        for (auto& v : variables) envp.push_back(v.data());
        argv.push_back(nullptr);
        envp.push_back(nullptr);
        const long descriptors = std::clamp(::sysconf(_SC_OPEN_MAX), 64L, 65536L);
        Descriptor failed, report;
        if (!pipe_of(failed, report) || !pipe_of(exited_, tell_exited_)) return std::unexpected(said("no pipe can be made"));

        pid_ = ::fork();
        if (pid_ < 0) return std::unexpected(said("no process can be made"));
        if (pid_ == 0) become(terminal.c_str(), program.cwd.c_str(), file->c_str(), argv.data(), envp.data(), report.fd, descriptors);
        report.reset();
        int why = 0;
        ssize_t got = 0;
        do got = ::read(failed.fd, &why, sizeof why);
        while (got < 0 && errno == EINTR);
        if (got == static_cast<ssize_t>(sizeof why)) {
            int status = 0;
            while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {}
            pid_ = -1;
            return std::unexpected(std::format("`{}` cannot be started: {}", program.argv.front(), std::strerror(why)));
        }
        ::fcntl(master_.fd, F_SETFL, ::fcntl(master_.fd, F_GETFL) | O_NONBLOCK);
        waiter_ = std::thread([this] { await(); });
        reader_ = std::thread([this] { relay(); });
        return {};
    }

    ~Running() override {
        if (waiter_.joinable()) {
            std::unique_lock held{lock_};
            if (!status_) {
                ::kill(-pid_, SIGHUP);
                ::kill(-pid_, SIGCONT);
                if (!over_.wait_for(held, kHangUp, [&] { return status_.has_value(); })) ::kill(-pid_, SIGKILL);
            }
            held.unlock();
            waiter_.join();
        }
        if (reader_.joinable()) reader_.join();
    }

    bool resize(Size size) override { return sized(master_.fd, size); }    // the program is signalled by it

    bool type(std::span<const std::byte> typed) override {
        const std::scoped_lock one{typing_};
        while (!typed.empty()) {
            {
                const std::scoped_lock held{lock_};
                if (status_) return false;
            }
            const auto written = ::write(master_.fd, typed.data(), typed.size());
            if (written > 0) {
                typed = typed.subspan(static_cast<std::size_t>(written));
                continue;
            }
            if (written < 0 && errno == EINTR) continue;
            if (written < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return false;
            pollfd room {master_.fd, POLLOUT, 0};
            if (::poll(&room, 1, kWriteWait) == 0) return false;
        }
        return true;
    }

private:
    void await() {
        int status = 0;
        pid_t got = 0;
        do got = ::waitpid(pid_, &status, 0);
        while (got < 0 && errno == EINTR);
        {
            const std::scoped_lock held{lock_};
            if (got == pid_ && WIFSIGNALED(status)) status_ = Status{WTERMSIG(status), true};
            else status_ = Status{got == pid_ && WIFEXITED(status) ? WEXITSTATUS(status) : -1, false};
        }
        over_.notify_all();
        const char byte = 0;
        (void)!::write(tell_exited_.fd, &byte, 1);
    }

    // One read of what was written; false at the end of it.
    bool read_once() {
        std::array<std::byte, 16384> buffer;
        const auto got = ::read(master_.fd, buffer.data(), buffer.size());
        if (got > 0) {
            output_(std::span(buffer).first(static_cast<std::size_t>(got)));
            return true;
        }
        return got < 0 && (errno == EINTR || errno == EAGAIN);
    }

    void relay() {
        std::array<pollfd, 2> waits {pollfd{master_.fd, POLLIN, 0}, pollfd{exited_.fd, POLLIN, 0}};
        for (;;) {
            if (::poll(waits.data(), waits.size(), -1) < 0 && errno != EINTR) break;
            if (waits[1].revents) break;
            // The program closed its side and runs on: only its end is left to wait for.
            if (waits[0].revents && !read_once()) waits[0].fd = -1;
        }
        // What it wrote before it ended is read; what another it left there still writes is not waited for.
        const auto until = std::chrono::steady_clock::now() + kTail;
        pollfd rest {master_.fd, POLLIN, 0};
        while (std::chrono::steady_clock::now() < until && ::poll(&rest, 1, 0) > 0 && read_once()) {}
        Status status;
        {
            std::unique_lock held{lock_};
            over_.wait(held, [&] { return status_.has_value(); });
            status = *status_;
        }
        ended_(status);
    }

    Output                  output_;
    Ended                   ended_;
    Descriptor              master_, exited_, tell_exited_;
    pid_t                   pid_ { -1 };
    std::mutex              lock_, typing_;
    std::condition_variable over_;
    std::optional<Status>   status_;
    std::thread             waiter_, reader_;
};

}  // namespace

std::string unavailable() {
    const Descriptor master {::posix_openpt(O_RDWR | O_NOCTTY)};
    if (master.fd < 0 || ::grantpt(master.fd) != 0 || ::unlockpt(master.fd) != 0 || !::ptsname(master.fd))
        return said("no terminal can be made");
    return {};
}

void stand_apart() {
    ::signal(SIGHUP, SIG_IGN);
    ::signal(SIGPIPE, SIG_IGN);
    (void)::setsid();    // refused to the leader of a group, which ignoring the hang-up still serves
}

std::vector<std::string> words_of(int argc, char** argv) { return {argv + std::min(argc, 1), argv + argc}; }

std::expected<std::unique_ptr<Session>, std::string> run(const Program& program, Size size, Output output, Ended ended) {
    if (program.argv.empty() || program.argv.front().empty()) return std::unexpected("no program is named");
    auto running = std::make_unique<Running>(std::move(output), std::move(ended));
    if (auto started = running->start(program, size); !started) return std::unexpected(started.error());
    return running;
}

}  // namespace openhal::terminal::pty
