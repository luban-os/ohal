// A program on a pseudo console of Windows (1809 and later), whose functions are looked up where this program
// runs. The console host draws the program's screen, and that drawing is what is written. Two threads for each
// program: one reads what the host writes, one waits for the program.
module;

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <fcntl.h>
#include <io.h>

module openhal.terminal.pty.session;

import std;
import openhal.terminal;

namespace openhal::terminal::pty {

namespace {

constexpr std::chrono::milliseconds kHangUp { 1000 };    // what a program is given to end, its console closed
constexpr std::chrono::milliseconds kQuiet { 50 };       // after its end: the host has drawn what it wrote last
constexpr std::chrono::milliseconds kTail { 500 };       // and this is waited for that at most
constexpr DWORD kCodePage = 10'000;                      // what setting the console's code page is given, in ms
constexpr DWORD kByConsole = 0xC000013A;                 // STATUS_CONTROL_C_EXIT: ended by its console
constexpr DWORD kKilled = 9;                             // the status of one that was ended here
// PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, which older headers lack, and PROC_THREAD_ATTRIBUTE_HANDLE_LIST.
constexpr DWORD_PTR kConsoleAttribute = 0x00020016, kHandlesAttribute = 0x00020002;
constexpr std::string_view kNoConsole = "no terminal can be made: this system has no pseudo console (Windows 10 1809 and later have)";

std::wstring wide(std::string_view text) {
    if (text.empty()) return {};
    const int length = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(length), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length);
    return out;
}

std::string narrow(std::wstring_view text) {
    if (text.empty()) return {};
    const int length = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(length), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), length, nullptr, nullptr);
    return out;
}

std::string said(std::string_view what, DWORD error) {
    wchar_t* text = nullptr;
    const DWORD length = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                          nullptr, error, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::string why = narrow({text, length});
    if (text) ::LocalFree(text);
    while (!why.empty() && std::string_view("\r\n .").contains(why.back())) why.pop_back();
    return why.empty() ? std::format("{}: error {}", what, error) : std::format("{}: {}", what, why);
}

struct Owned {
    HANDLE h { nullptr };
    Owned() = default;
    explicit Owned(HANDLE from) : h(from == INVALID_HANDLE_VALUE ? nullptr : from) {}
    Owned(const Owned&) = delete;
    Owned& operator=(const Owned&) = delete;
    ~Owned() { reset(); }
    void reset(HANDLE with = nullptr) {
        if (h) ::CloseHandle(h);
        h = with;
    }
};

struct Consoles {
    HRESULT(WINAPI* create)(COORD, HANDLE, HANDLE, DWORD, void**);
    HRESULT(WINAPI* resize)(void*, COORD);
    void(WINAPI* close)(void*);
};

const Consoles* consoles() {
    static const auto found = []() -> std::optional<Consoles> {
        const HMODULE kernel = ::GetModuleHandleW(L"kernel32.dll");
        if (!kernel) return std::nullopt;
        Consoles of {};
        of.create = reinterpret_cast<decltype(of.create)>(::GetProcAddress(kernel, "CreatePseudoConsole"));
        of.resize = reinterpret_cast<decltype(of.resize)>(::GetProcAddress(kernel, "ResizePseudoConsole"));
        of.close = reinterpret_cast<decltype(of.close)>(::GetProcAddress(kernel, "ClosePseudoConsole"));
        if (!of.create || !of.resize || !of.close) return std::nullopt;
        return of;
    }();
    return found ? &*found : nullptr;
}

COORD cells(Size size) {
    const auto side = [](std::uint16_t value) { return static_cast<SHORT>(std::min<int>(value, 0x7fff)); };
    return {side(size.cols), side(size.rows)};
}

// A pseudo console and this side's ends of its two pipes: what is typed goes into `in`, what the host writes
// comes out of `out`.
class Console {
public:
    Owned in, out;

    Console() = default;
    ~Console() {
        out.reset();    // a host that still draws is not waited for
        close();
    }

    std::expected<void, std::string> make(Size size) {
        if (!consoles()) return std::unexpected(std::string(kNoConsole));
        HANDLE typed_from = nullptr, typed_to = nullptr, drawn_from = nullptr, drawn_to = nullptr;
        if (!::CreatePipe(&typed_from, &typed_to, nullptr, 0)) return std::unexpected(said("no pipe can be made", ::GetLastError()));
        const Owned hosts_in {typed_from};
        in.reset(typed_to);
        if (!::CreatePipe(&drawn_from, &drawn_to, nullptr, 0)) return std::unexpected(said("no pipe can be made", ::GetLastError()));
        const Owned hosts_out {drawn_to};
        out.reset(drawn_from);
        // The host holds handles of its own to its two ends; these are closed here, so that its end is seen.
        const HRESULT made = consoles()->create(cells(size), hosts_in.h, hosts_out.h, 0, &console_);
        if (FAILED(made)) {
            console_ = nullptr;
            return std::unexpected(said("no terminal can be made", static_cast<DWORD>(made)));
        }
        return {};
    }

    void* handle() const { return console_; }
    bool resize(Size size) {
        const std::scoped_lock held{lock_};
        return console_ && SUCCEEDED(consoles()->resize(console_, cells(size)));
    }
    // Every program on it is told that it closes, and ended; the host draws what is left and ends. Where the
    // system waits for that, what the host draws has to be read meanwhile.
    void close() {
        const std::scoped_lock held{lock_};
        if (console_) consoles()->close(std::exchange(console_, nullptr));
    }

private:
    std::mutex lock_;
    void*      console_ { nullptr };
};

// A process on the console `on`. With `only`, that handle is its three streams and the one handle it is
// given; with none, its streams are the console's.
std::expected<PROCESS_INFORMATION, DWORD> spawn(void* on, const std::wstring& file, std::wstring line, wchar_t* variables,
                                                const wchar_t* directory, std::wstring title, HANDLE only, DWORD flags) {
    const DWORD count = only ? 2 : 1;
    SIZE_T needed = 0;
    ::InitializeProcThreadAttributeList(nullptr, count, 0, &needed);
    std::vector<std::byte> memory(needed);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.data());
    if (!::InitializeProcThreadAttributeList(attributes, count, 0, &needed)) return std::unexpected(::GetLastError());
    std::expected<PROCESS_INFORMATION, DWORD> made = std::unexpected(DWORD{0});
    if (::UpdateProcThreadAttribute(attributes, 0, kConsoleAttribute, on, sizeof on, nullptr, nullptr)
        && (!only || ::UpdateProcThreadAttribute(attributes, 0, kHandlesAttribute, &only, sizeof only, nullptr, nullptr))) {
        STARTUPINFOEXW startup {};
        startup.StartupInfo.cb = sizeof startup;
        startup.StartupInfo.lpTitle = title.data();
        // The streams are named even where none is given: else this program's own, where they are no
        // console's, would become the new program's.
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = startup.StartupInfo.hStdOutput = startup.StartupInfo.hStdError =
            only ? only : INVALID_HANDLE_VALUE;
        startup.lpAttributeList = attributes;
        PROCESS_INFORMATION information {};
        if (::CreateProcessW(file.c_str(), line.data(), nullptr, nullptr, only != nullptr,
                             flags | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, variables, directory,
                             &startup.StartupInfo, &information))
            made = information;
        else
            made = std::unexpected(::GetLastError());
    } else {
        made = std::unexpected(::GetLastError());
    }
    ::DeleteProcThreadAttributeList(attributes);
    return made;
}

// A program that reads and writes bytes does so in the console's code page: this system's own program for
// that sets UTF-8 on the console, before the program on it runs.
void speak_utf8(void* on, const std::wstring& title) {
    wchar_t system[MAX_PATH];
    const UINT length = ::GetSystemDirectoryW(system, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return;
    SECURITY_ATTRIBUTES inherited {sizeof inherited, nullptr, TRUE};
    const Owned nothing {::CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited,
                                       OPEN_EXISTING, 0, nullptr)};
    if (!nothing.h) return;
    const auto made = spawn(on, std::wstring(system, length) + L"\\chcp.com", L"chcp.com 65001", nullptr, nullptr, title, nothing.h, 0);
    if (!made) return;
    const Owned process {made->hProcess}, thread {made->hThread};
    if (::WaitForSingleObject(process.h, kCodePage) != WAIT_OBJECT_0) ::TerminateProcess(process.h, 1);
}

// The file a program's name stands for: itself when it has a directory, else the first on PATH. `.exe` may be
// left out of it.
std::optional<std::filesystem::path> file_of(const Program& program) {
    namespace fs = std::filesystem;
    const fs::path name {wide(program.argv.front())};
    const auto at = [](const fs::path& named) -> std::optional<fs::path> {
        fs::path extended = named;
        extended += L".exe";
        for (const auto& file : named.has_extension() ? std::array{named, extended} : std::array{extended, named}) {
            std::error_code ignored;
            if (fs::is_regular_file(file, ignored)) return file;
        }
        return std::nullopt;
    };
    if (name.has_parent_path() || name.has_root_path()) return at(program.cwd.empty() ? name : fs::path(wide(program.cwd)) / name);

    std::wstring path(::GetEnvironmentVariableW(L"PATH", nullptr, 0), L'\0');
    path.resize(::GetEnvironmentVariableW(L"PATH", path.data(), static_cast<DWORD>(path.size())));
    for (const auto& [variable, value] : program.env)
        if (::CompareStringOrdinal(wide(variable).c_str(), -1, L"PATH", -1, TRUE) == CSTR_EQUAL) path = wide(value);
    for (const auto part : std::views::split(std::wstring_view(path), L';')) {
        std::wstring directory(part.begin(), part.end());
        std::erase(directory, L'"');
        if (directory.empty()) continue;
        if (auto file = at(fs::path(directory) / name)) return file;
    }
    return std::nullopt;
}

// One more word of a command line, so that the C library's reading of it gives the word back.
void append(std::wstring& line, std::wstring_view word) {
    if (!line.empty()) line += L' ';
    if (!word.empty() && word.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
        line += word;
        return;
    }
    line += L'"';
    std::size_t slashes = 0;    // they count only before a quote
    for (const wchar_t c : word) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        line.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        line += c;
    }
    line.append(2 * slashes, L'\\');
    line += L'"';
}

// The environment of the program: this one's, then what is asked over it.
std::wstring environment(const Program& program) {
    struct Before {
        bool operator()(const std::wstring& a, const std::wstring& b) const {
            return ::CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
        }
    };
    std::map<std::wstring, std::wstring, Before> variables;
    if (wchar_t* block = ::GetEnvironmentStringsW()) {
        for (const wchar_t* entry = block; *entry;) {
            const std::wstring_view text = entry;
            const auto equals = text.find(L'=', 1);    // a name may begin with one
            if (equals != std::wstring_view::npos) variables[std::wstring(text.substr(0, equals))] = text.substr(equals + 1);
            entry += text.size() + 1;
        }
        ::FreeEnvironmentStringsW(block);
    }
    variables.try_emplace(L"TERM", L"xterm-256color");
    for (const auto& [name, value] : program.env) variables[wide(name)] = wide(value);
    std::wstring block;
    for (const auto& [name, value] : variables) ((block += name) += L'=') += value + L'\0';
    block += L'\0';
    return block;
}

// The host asks whoever looks to report keys in this system's own form (`CSI ? 9001 h`), which what is typed to
// a terminal is not in: that request is taken out of what is written, however it is cut.
class WithoutKeyRequests {
public:
    std::string take(std::string_view more) {
        std::string text = std::exchange(held_, {});
        text += more;
        for (const std::string_view request : {"\x1b[?9001h", "\x1b[?9001l"})
            for (auto at = text.find(request); at != std::string::npos; at = text.find(request, at)) text.erase(at, request.size());
        // What may be the beginning of one waits for what follows.
        const auto escape = text.rfind('\x1b');
        if (escape != std::string::npos && std::string_view("\x1b[?9001").starts_with(std::string_view(text).substr(escape))) {
            held_ = text.substr(escape);
            text.erase(escape);
        }
        return text;
    }
    std::string rest() { return std::exchange(held_, {}); }

private:
    std::string held_;
};

class Running final : public Session {
public:
    Running(Output output, Ended ended) : output_(std::move(output)), ended_(std::move(ended)) {}

    std::expected<void, std::string> start(const Program& program, Size size) {
        const std::string& name = program.argv.front();
        const auto file = file_of(program);
        if (!file) return std::unexpected(std::format("`{}` is not a program", name));
        const std::wstring directory = wide(program.cwd);
        std::error_code ignored;
        if (!directory.empty() && !std::filesystem::is_directory(directory, ignored))
            return std::unexpected(std::format("`{}` cannot be started: `{}` is no directory", name, program.cwd));
        if (auto made = console_.make(size); !made) return made;

        std::wstring line, variables = environment(program);
        for (const auto& word : program.argv) append(line, wide(word));
        // A program started by one that ignores the interrupt would ignore it too.
        ::SetConsoleCtrlHandler(nullptr, FALSE);
        const std::wstring title = wide(name);
        const auto made = spawn(console_.handle(), file->wstring(), line, variables.data(),
                                directory.empty() ? nullptr : directory.c_str(), title, nullptr, CREATE_SUSPENDED);
        if (!made) return std::unexpected(said(std::format("`{}` cannot be started", name), made.error()));
        process_.reset(made->hProcess);
        const Owned thread {made->hThread};
        reader_ = std::thread([this] { relay(); });
        speak_utf8(console_.handle(), title);    // the program is held until then
        ::ResumeThread(thread.h);
        waiter_ = std::thread([this] { await(); });
        return {};
    }

    ~Running() override {
        if (waiter_.joinable()) {
            std::thread hang_up;
            {
                std::unique_lock held{lock_};
                if (!status_) {
                    hung_up_ = true;
                    // Apart, because closing may wait for the programs on the console to end.
                    hang_up = std::thread([this] { console_.close(); });
                    if (!over_.wait_for(held, kHangUp, [&] { return status_.has_value(); })) {
                        killed_ = true;
                        ::TerminateProcess(process_.h, kKilled);
                    }
                }
            }
            if (hang_up.joinable()) hang_up.join();
            waiter_.join();
        }
        if (reader_.joinable()) reader_.join();
    }

    bool resize(Size size) override { return console_.resize(size); }

    bool type(std::span<const std::byte> typed) override {
        const std::scoped_lock one{typing_};
        while (!typed.empty()) {
            {
                const std::scoped_lock held{lock_};
                if (status_) return false;
            }
            DWORD written = 0;
            const auto piece = static_cast<DWORD>(std::min<std::size_t>(typed.size(), 4096));
            if (!::WriteFile(console_.in.h, typed.data(), piece, &written, nullptr)) return false;
            typed = typed.subspan(written);
        }
        return true;
    }

private:
    Status status_of(DWORD code) const {
        if (killed_) return {static_cast<int>(kKilled), true};
        // Ended by its console: closed here (a hang-up), else by what is typed to interrupt.
        if (code == kByConsole) return {hung_up_ ? 1 : 2, true};
        return {static_cast<int>(code), false};
    }

    void await() {
        ::WaitForSingleObject(process_.h, INFINITE);
        DWORD code = 0;
        ::GetExitCodeProcess(process_.h, &code);
        const auto ended = std::chrono::steady_clock::now();
        {
            const std::scoped_lock held{lock_};
            status_ = status_of(code);
        }
        over_.notify_all();
        // What it wrote last may still be on its way out of the host: the console is closed when that is quiet.
        for (auto now = ended; now - ended < kTail; now = std::chrono::steady_clock::now()) {
            {
                const std::scoped_lock held{lock_};
                if (now - std::max(drawn_at_, ended) >= kQuiet) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        console_.close();
    }

    void give(std::string_view drawn) {
        if (!drawn.empty()) output_(std::as_bytes(std::span(drawn)));
    }

    void relay() {
        std::array<char, 16384> buffer;
        WithoutKeyRequests passed;
        DWORD got = 0;
        // Until the host has ended: all it drew has then been read.
        while (::ReadFile(console_.out.h, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr)) {
            {
                const std::scoped_lock held{lock_};
                drawn_at_ = std::chrono::steady_clock::now();
            }
            give(passed.take({buffer.data(), got}));
        }
        give(passed.rest());
        Status status;
        {
            std::unique_lock held{lock_};
            over_.wait(held, [&] { return status_.has_value(); });
            status = *status_;
        }
        ended_(status);
    }

    Output                                output_;
    Ended                                 ended_;
    Console                               console_;
    Owned                                 process_;
    std::mutex                            lock_, typing_;
    std::condition_variable               over_;
    std::optional<Status>                 status_;
    std::chrono::steady_clock::time_point drawn_at_;
    bool                                  hung_up_ { false }, killed_ { false };
    std::thread                           waiter_, reader_;
};

}  // namespace

std::string unavailable() {
    Console probe;
    const auto made = probe.make({80, 24});
    return made ? std::string() : made.error();
}

void stand_apart() {
    // A console that closes ends every program on it: this one leaves the one it was started from.
    ::FreeConsole();
    // What it says on standard output is read as bytes: no line end is rewritten.
    if (::GetStdHandle(STD_OUTPUT_HANDLE)) (void)::_setmode(1, _O_BINARY);
}

std::vector<std::string> words_of(int argc, char** argv) {
    // The C library's words are in the system's code page: these are read from the line this program was
    // started with.
    using Split = wchar_t**(WINAPI*)(const wchar_t*, int*);
    const HMODULE shell = ::LoadLibraryExW(L"shell32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto split = shell ? reinterpret_cast<Split>(::GetProcAddress(shell, "CommandLineToArgvW")) : nullptr;
    int count = 0;
    wchar_t** all = split ? split(::GetCommandLineW(), &count) : nullptr;
    if (!all) return {argv + std::min(argc, 1), argv + argc};
    std::vector<std::string> words;
    for (int i = 1; i < count; ++i) words.push_back(narrow(all[i]));
    ::LocalFree(all);
    return words;
}

std::expected<std::unique_ptr<Session>, std::string> run(const Program& program, Size size, Output output, Ended ended) {
    if (program.argv.empty() || program.argv.front().empty()) return std::unexpected("no program is named");
    auto running = std::make_unique<Running>(std::move(output), std::move(ended));
    if (auto started = running->start(program, size); !started) return std::unexpected(started.error());
    return running;
}

}  // namespace openhal::terminal::pty
