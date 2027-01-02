// openhal.audio.server: the sound of a system that has a sound server which speaks PulseAudio's native protocol, as PipeWire
// does too. The protocol is spoken here, over a connection at a name, and no library of the system's is asked for: such a
// one may not be loadable by a program that was built elsewhere.
//
// Of the protocol (PulseAudio's src/pulsecore/native-common.h) this is version 14: what later ones add is not needed, and every
// server since 2009 speaks it.
export module openhal.audio.server;

import std;
export import openhal.audio.provider;
import openhal.audio.needs;

export namespace openhal::audio {

// Where one is looked for: what PULSE_SERVER names, or the name in the user's run-time directory.
std::vector<std::string> server_places();
// None where nobody serves.
std::unique_ptr<Backend> by_server(std::vector<std::string> places = server_places());

}  // namespace openhal::audio

module :private;

import openkal.conn;
import openkal.stream;

namespace openhal::audio {

namespace {

namespace fs = std::filesystem;

enum Command : std::uint32_t {
    error = 0, reply = 2, create_playback = 3, delete_playback = 4, create_record = 5, delete_record = 6, auth = 8, set_client_name = 9,
    get_playback_latency = 14, get_server_info = 20, get_sinks = 22, get_sources = 24, get_record_latency = 57, request = 61,
    underflow = 63, playback_killed = 64, record_killed = 65, set_playback_held = 72, set_record_held = 73,
};
constexpr std::uint32_t kNone = ~0u, kVersion = 14, kVersionMask = 0xffff, kFull = 0x10000;
constexpr std::size_t   kCookie = 256, kHead = 20, kMostFrame = 16u << 20, kMostSound = 64u << 10;

// A message's fields, each with its kind before it, most significant byte first.
class Written {
public:
    Written(std::uint32_t command, std::uint32_t tag) { number(command), number(tag); }
    void number(std::uint32_t v) { kind('L'), plain(v); }
    void truth(bool v) { kind(v ? '1' : '0'); }
    void none() { kind('N'); }
    void text(std::string_view v) { kind('t'), put(v), out_.push_back(std::byte{0}); }
    void raw(std::span<const std::byte> v) { kind('x'), plain(static_cast<std::uint32_t>(v.size())), out_.insert(out_.end(), v.begin(), v.end()); }
    void time() { kind('T'), plain(0), plain(0); }
    void form(const Format& f) {
        kind('a'), byte(f.sample == Sample::float32 ? 5 : 3), byte(static_cast<std::uint8_t>(f.channels)), plain(f.rate);
        kind('m'), byte(static_cast<std::uint8_t>(f.channels));
        static constexpr std::array<std::uint8_t, 10> kPlaces{0, 1, 2, 3, 7, 5, 6, 4, 10, 11};    // of `Position`
        for (const auto at : positions(f.channels)) byte(kPlaces[std::to_underlying(at)]);
    }
    void loudness(std::uint32_t channels) {
        kind('v'), byte(static_cast<std::uint8_t>(channels));
        for (std::uint32_t c = 0; c < channels; ++c) plain(kFull);
    }
    void about(std::initializer_list<std::pair<std::string_view, std::string_view>> all) {
        kind('P');
        for (const auto& [name, value] : all) {
            const std::string whole{value};    // its end is part of it
            text(name), number(static_cast<std::uint32_t>(whole.size() + 1)), raw(std::as_bytes(std::span(whole.c_str(), whole.size() + 1)));
        }
        none();
    }
    std::span<const std::byte> all() const { return out_; }

private:
    void byte(std::uint8_t v) { out_.push_back(std::byte{v}); }
    void kind(char k) { byte(static_cast<std::uint8_t>(k)); }
    void plain(std::uint32_t v) { for (const int by : {24, 16, 8, 0}) byte(static_cast<std::uint8_t>(v >> by)); }
    void put(std::string_view v) { for (const char c : v) out_.push_back(static_cast<std::byte>(c)); }
    std::vector<std::byte> out_;
};

// Read in the order they were written. What is not of the kind that is asked for ends it: nothing more is read, and `ok` says so.
class Read {
public:
    explicit Read(std::span<const std::byte> all) : left_{all} {}
    bool ok() const { return ok_; }
    bool over() const { return left_.empty(); }
    std::uint32_t number() { return is('L') ? plain() : 0; }
    bool truth() {
        if (!left_.empty() && left_[0] == std::byte{'1'}) return left_ = left_.subspan(1), true;
        return is('0'), false;
    }
    std::string text() {
        if (!left_.empty() && left_[0] == std::byte{'N'}) return left_ = left_.subspan(1), std::string{};
        if (!is('t')) return {};
        const auto end = std::ranges::find(left_, std::byte{0});
        if (end == left_.end()) return ok_ = false, std::string{};
        std::string out(reinterpret_cast<const char*>(left_.data()), static_cast<std::size_t>(end - left_.begin()));
        left_ = left_.subspan(out.size() + 1);
        return out;
    }
    std::uint64_t microseconds() { return is('U') ? wide() : 0; }
    std::int64_t  place() { return is('r') ? static_cast<std::int64_t>(wide()) : 0; }
    std::uint64_t count() { return is('R') ? wide() : 0; }
    void time() { if (is('T')) plain(), plain(); }
    std::pair<std::uint32_t, std::uint32_t> form() {    // the rate and the channels
        if (!is('a')) return {};
        byte();
        const std::uint32_t channels = byte();
        return {plain(), channels};
    }
    void places() { if (is('m')) skip(byte()); }
    void loudness() { if (is('v')) skip(std::size_t{4} * byte()); }
    void level() { if (is('V')) plain(); }
    void about() {
        if (!is('P')) return;
        while (ok_ && !text().empty()) {
            number();
            if (is('x')) skip(plain());
        }
    }

private:
    bool is(char kind) {
        ok_ = ok_ && !left_.empty() && left_[0] == static_cast<std::byte>(kind);
        if (ok_) left_ = left_.subspan(1);
        return ok_;
    }
    void skip(std::size_t bytes) { ok_ = ok_ && bytes <= left_.size(), left_ = ok_ ? left_.subspan(bytes) : std::span<const std::byte>{}; }
    std::uint8_t byte() {
        if (!ok_ || left_.empty()) return ok_ = false, std::uint8_t{0};
        const auto v = static_cast<std::uint8_t>(left_[0]);
        left_ = left_.subspan(1);
        return v;
    }
    std::uint32_t plain() {
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v = v << 8 | byte();
        return v;
    }
    std::uint64_t wide() {
        const std::uint64_t high = plain();
        return high << 32 | plain();
    }
    std::span<const std::byte> left_;
    bool                       ok_ { true };
};

std::string reason(std::uint32_t code) {
    static constexpr std::array<std::string_view, 26> kAll{"nothing", "it is not allowed", "it knows no such command", "it is not as it should be", "it is there already", "there is no such thing",
        "it refuses the connection", "it was not understood", "it took too long", "it does not know who asks", "an error of its own", "the connection ended", "it was ended there", "it is no such server",
        "a part of it did not start", "it is not in a state for it", "there is nothing", "another version", "it is too large", "it does not do that", "an error it does not know", "it has no such part",
        "it is obsolete", "it is not made yet", "the client was duplicated", "input or output failed"};
    return code < kAll.size() ? std::string(kAll[code]) : code == 26 ? "it is busy" : std::format("error {}", code);
}

class Server final : public Backend {
public:
    // One that answers, or none.
    static std::unique_ptr<Server> at(std::string place) {
        auto made = std::unique_ptr<Server>(new Server{std::move(place)});
        return made->served() ? std::move(made) : nullptr;
    }
    ~Server() override { leave(); }

    std::vector<std::string> parts() const override { return {std::string(part::play), std::string(part::record), std::string(part::latency)}; }

    std::vector<Heard_at> endpoints() override {
        if (!served()) leave(), connect();
        const auto about = asks(get_server_info), sinks = asks(get_sinks), sources = asks(get_sources);
        if (!about || !sinks || !sources) return {};
        Read said{*about};
        for (int i = 0; i < 4; ++i) said.text();    // its name, version, user and host
        said.form();
        const auto sink = said.text(), source = said.text();
        {
            const std::lock_guard held{mutex_};
            sink_ = sink;
        }
        std::vector<Heard_at> out;
        for (const bool records : {false, true})
            for (Read r{records ? *sources : *sinks}; !r.over();) {
                r.number();
                const auto name = r.text(), description = r.text();
                const auto [rate, channels] = r.form();
                r.places(), r.number(), r.loudness(), r.truth();
                const auto heard = r.number();    // of a source: the sink it listens to, or none
                r.text(), r.microseconds(), r.text(), r.number(), r.about(), r.microseconds();
                if (!r.ok()) return end("it said what is no list of endpoints"), std::vector<Heard_at>{};
                if (records && heard != kNone) continue;
                out.push_back({{.kind = records ? Kind::AudioInput : Kind::AudioOutput, .id = name, .name = description.empty() ? name : description}, name == (records ? source : sink), rate, channels});
            }
        return out;
    }

    std::expected<std::shared_ptr<void>, std::string> open(Direction direction, const Format& format, const std::string& endpoint, std::shared_ptr<Moves> moves) override {
        const bool out = direction == Direction::output;
        const auto line = std::make_shared<Line>(format, out, moves);
        std::uint32_t tag = 0;
        {
            const std::lock_guard held{mutex_};
            if (over_) return std::unexpected("the sound server is gone");
            if (out) line->lies.emplace(needs_, endpoint.empty() ? sink_ : endpoint, format.rate, may_lie(*moves));
            else line->piece = piece_of(*line);
            tag = line->tag = next_++;
            lines_.push_back(line);
        }
        Written w{out ? create_playback : create_record, tag};
        w.form(format), w.number(kNone);
        endpoint.empty() ? w.none() : w.text(endpoint);
        w.number(kNone), w.truth(false);
        // How much is held there, before it begins, and asked for at once; and a number no other has, for those of one are played together.
        if (out) holds(w, *line), w.number(tag), w.loudness(format.channels);
        else w.number(line->piece * static_cast<std::uint32_t>(format.frame_bytes()));
        for (int i = 0; i < 7; ++i) w.truth(false);    // as it finds best, and it may be moved
        w.truth(false), w.truth(true);                 // the delay is of the endpoint as well
        w.about({{"media.name", out ? "sound" : "recording"}});
        if (out) w.truth(false);                       // as loud as it was last
        else w.number(kNone);
        w.truth(false);
        if (!sends(kNone, w.all())) return std::unexpected("the sound server is gone");
        // The server's thread calls it with the lock held: after this it is called no more.
        return std::shared_ptr<void>(line.get(), [this, line](void*) {
            {
                const std::lock_guard held{mutex_};
                line->moves.reset();
                if (line->channel == kNone && !over_) return;    // its number has not come: it ends when it does
                std::erase(lines_, line);
            }
            ends(*line);
        });
    }

private:
    struct Line {
        Line(const Format& f, bool o, std::shared_ptr<Moves> m) : format{f}, out{o}, moves{std::move(m)} {}
        Format                                format;
        bool                                  out;
        std::shared_ptr<Moves>                moves;
        std::optional<Lies>                   lies;          // of an output: what is at the server
        std::uint32_t                         piece { 0 };   // of an input: what comes at once
        std::uint32_t                         tag { 0 }, channel { kNone }, asked { 0 }, delay { 0 };    // `asked`: the question how late it is
        std::chrono::steady_clock::time_point when {};
    };
    struct Answer { bool has { false }; std::optional<std::vector<std::byte>> said; };

    explicit Server(std::string place) : place_{std::move(place)} { connect(); }

    bool served() {
        const std::lock_guard held{mutex_};
        return !over_;
    }

    void connect() {
        auto dialled = link::dial(place_);
        if (!dialled) return;
        {
            const std::lock_guard held{mutex_};
            connection_ = *std::move(dialled), over_ = false;
        }
        reads_ = std::jthread{[this] { hears(); }};
        // It knows its own user by the connection; one of another's asks for the secret that both can read.
        std::vector<std::byte> cookie(kCookie);
        for (const auto& at : cookies()) {
            std::ifstream in{at, std::ios::binary};
            if (in && in.read(reinterpret_cast<char*>(cookie.data()), kCookie)) break;
            std::ranges::fill(cookie, std::byte{0});
        }
        Written who{auth, tag()};
        who.number(kVersion), who.raw(cookie);
        const auto version = asks(who);
        if (!version) return end("it does not know who asks");
        if (const auto v = Read{*version}.number() & kVersionMask; v < kVersion) return end("it is older than it may be");
        Written name{set_client_name, tag()};
        name.about({{"application.name", "openhal-audio"}});
        if (!asks(name)) end("it takes no name");
    }
    static std::vector<fs::path> cookies() {
        std::vector<fs::path> out;
        if (const auto* const said = std::getenv("PULSE_COOKIE"); said && *said) out.emplace_back(said);
        if (const auto* const home = std::getenv("HOME"); home && *home) out.push_back(fs::path{home} / ".config/pulse/cookie");
        return out;
    }

    void leave() {
        if (reads_.joinable()) kal_conn_shutdown(conn(), static_cast<int>(kal::conn::shut::both)), reads_.join();
        const std::lock_guard held{mutex_};
        over_ = true;
        lines_.clear(), answers_.clear();
        connection_ = {};
    }
    // Nothing more is heard of it.
    void end(const std::string& why) {
        kal_conn_shutdown(conn(), static_cast<int>(kal::conn::shut::both));
        const std::lock_guard held{mutex_};
        over_ = true;
        for (const auto& line : lines_)
            if (line->moves) line->moves->fails(std::format("the sound server ended it: {}", why));
        lines_.clear();
        changed_.notify_all();
    }

    kal_conn conn() const { return kal_conn{connection_.get().h}; }
    std::uint32_t tag() {
        const std::lock_guard held{mutex_};
        return next_++;
    }

    // One frame: to a stream, or to the server itself.
    bool sends(std::uint32_t channel, std::span<const std::byte> bytes) {
        std::vector<std::byte> frame(kHead);
        const auto word = [&](std::size_t at, std::uint32_t v) { for (int i = 0; i < 4; ++i) frame[at * 4 + static_cast<std::size_t>(i)] = static_cast<std::byte>(v >> (24 - 8 * i)); };
        word(0, static_cast<std::uint32_t>(bytes.size())), word(1, channel);
        frame.insert(frame.end(), bytes.begin(), bytes.end());
        const std::lock_guard held{sending_};
        for (std::span<const std::byte> left{frame}; !left.empty();) {
            const auto done = kal_stream_write(kal::conn::stream_of(conn()), left.data(), left.size());
            if (done <= 0) return false;
            left = left.subspan(static_cast<std::size_t>(done));
        }
        return true;
    }

    // What it answers, within three seconds: a server that takes longer is one that does not serve.
    std::optional<std::vector<std::byte>> asks(Command command) { return asks(Written{command, tag()}); }
    std::optional<std::vector<std::byte>> asks(const Written& question) {
        const auto of = tag_of(question);
        {
            const std::lock_guard held{mutex_};
            if (over_) return std::nullopt;
            answers_[of];
        }
        if (!sends(kNone, question.all())) return end("the connection ended"), std::nullopt;
        std::unique_lock held{mutex_};
        const bool came = changed_.wait_for(held, std::chrono::seconds{3}, [&] { return over_ || answers_[of].has; });
        auto answer = std::move(answers_[of].said);
        answers_.erase(of);
        if (!came) held.unlock(), end("it does not answer");
        return answer;
    }
    static std::uint32_t tag_of(const Written& question) {
        Read r{question.all()};
        r.number();
        return r.number();
    }

    void ends(const Line& line) {
        if (line.channel == kNone) return;
        Written w{line.out ? delete_playback : delete_record, tag()};
        w.number(line.channel);
        sends(kNone, w.all());    // and what it answers is not waited for
    }

    bool fills(std::span<std::byte> bytes) {
        while (!bytes.empty()) {
            const auto done = kal_stream_read(kal::conn::stream_of(conn()), bytes.data(), bytes.size());
            if (done <= 0) return false;
            bytes = bytes.subspan(static_cast<std::size_t>(done));
        }
        return true;
    }

    void hears() {
        std::array<std::byte, kHead> head;
        std::vector<std::byte>       body;
        while (fills(head)) {
            const auto word = [&](std::size_t at) {
                std::uint32_t v = 0;
                for (std::size_t i = 0; i < 4; ++i) v = v << 8 | static_cast<std::uint32_t>(head[at * 4 + i]);
                return v;
            };
            const auto length = word(0), channel = word(1);
            if (length > kMostFrame || (word(4) & 0xff000000u) != 0) return end("it said what was not asked for");    // memory both would share
            body.resize(length);
            if (!fills(body)) break;
            if (channel == kNone) told(body);
            else recorded(channel, body);
        }
        end("the connection ended");
    }

    void told(std::span<const std::byte> body) {
        Read       r{body};
        const auto command = r.number(), of = r.number();
        if (!r.ok()) return end("it said what is no message");
        if (command == reply || command == error) {
            std::shared_ptr<Line> line, gone;
            std::uint32_t         wants = 0;
            {
                const std::lock_guard held{mutex_};
                if (const auto at = answers_.find(of); at != answers_.end()) {
                    at->second.has = true;
                    if (command == reply) at->second.said.emplace(body.begin() + 10, body.end());    // after two numbers
                    return changed_.notify_all();
                }
                if (const auto at = std::ranges::find(lines_, of, &Line::tag); at != lines_.end()) {
                    line = *at;
                    if (command == error) {
                        if (line->moves) line->moves->fails(std::format("the sound server refuses: {}", reason(r.number())));
                        lines_.erase(at);
                        return;
                    }
                    line->channel = r.number(), r.number();
                    if (line->out) wants = r.number();
                    if (!line->moves) gone = line, lines_.erase(at);
                } else if (const auto late = std::ranges::find(lines_, of, &Line::asked); late != lines_.end() && command == reply) return is_late(**late, r);
            }
            if (gone) return ends(*gone);
            if (line && line->out) plays(line->channel, wants);
        } else if (command == request) {
            const auto channel = r.number(), wants = r.number();
            if (r.ok()) plays(channel, wants);
        } else if (command == playback_killed || command == record_killed) {
            const auto channel = r.number();
            const std::lock_guard held{mutex_};
            const auto at = std::ranges::find_if(lines_, [&](const auto& l) { return l->channel == channel && l->out == (command == playback_killed); });
            if (at == lines_.end()) return;
            if ((*at)->moves) (*at)->moves->fails("the sound server ended it");
            lines_.erase(at);
        }
        else if (command == underflow) lacks(r.number());
        // What else it tells of is nothing this one does anything about.
    }

    static void holds(Written& w, const Line& line) {
        const auto frame = static_cast<std::uint32_t>(line.format.frame_bytes()), held = line.lies->frames();
        w.number(held * frame), w.number(kNone), w.number(std::max(held / 4, line.format.rate / 400) * frame);    // it begins once all of that is there
    }
    Written held_anew(const Line& line) {
        Written w{set_playback_held, next_++};
        w.number(line.channel), w.number(kNone), holds(w, line), w.truth(true), w.truth(false);
        return w;
    }
    // Of what may lie there the endpoint makes a fifth ahead, which the server has it do by what lies at itself.
    static std::uint32_t may_lie(const Moves& moves) { return static_cast<std::uint32_t>(std::uint64_t{moves.may_lie()} * 4 / 5); }
    static std::uint32_t piece_of(const Line& line) { return std::max(line.moves->may_lie(), line.format.rate / 400); }
    // There was nothing to be played in time.
    void lacks(std::uint32_t channel) {
        std::optional<Written> anew;
        {
            const std::lock_guard held{mutex_};
            if (const auto line = of(channel, true); line && line->lies->lacked()) anew = held_anew(*line);
        }
        if (anew) sends(kNone, anew->all());
    }

    void plays(std::uint32_t channel, std::uint32_t wants) {
        std::vector<std::byte> sound;
        bool                   asks_how_late = false;
        std::uint32_t          question = 0;
        while (wants != 0) {
            std::optional<Written> anew;
            {
                const std::lock_guard held{mutex_};
                const auto line = of(channel, true);
                if (!line || !line->moves) return;
                const auto frame = static_cast<std::uint32_t>(line->format.frame_bytes());
                if (line->lies->turns(may_lie(*line->moves), line->moves->there(), wants / frame)) anew = held_anew(*line);
                const auto piece = std::min<std::uint32_t>(wants, static_cast<std::uint32_t>(kMostSound));
                sound.assign(std::max(piece / frame, 1u) * frame, std::byte{0});
                line->moves->play(sound, line->delay);
                asks_how_late = asks(*line, question);
            }
            if ((anew && !sends(kNone, anew->all())) || !sends(channel, sound)) return;
            wants -= std::min(wants, static_cast<std::uint32_t>(sound.size()));
        }
        if (asks_how_late) how_late(channel, true, question);
    }

    void recorded(std::uint32_t channel, std::span<const std::byte> sound) {
        bool                   asks_how_late = false;
        std::uint32_t          question = 0;
        std::optional<Written> anew;
        {
            const std::lock_guard held{mutex_};
            const auto line = of(channel, false);
            if (!line || !line->moves) return;
            if (const auto piece = piece_of(*line); piece != std::exchange(line->piece, piece)) {
                anew = Written{set_record_held, next_++};
                anew->number(channel), anew->number(kNone), anew->number(piece * static_cast<std::uint32_t>(line->format.frame_bytes())), anew->truth(false), anew->truth(false);
            }
            line->moves->recorded(sound.first(sound.size() / line->format.frame_bytes() * line->format.frame_bytes()), line->delay);
            asks_how_late = asks(*line, question);
        }
        if (anew) sends(kNone, anew->all());
        if (asks_how_late) how_late(channel, false, question);
    }

    std::shared_ptr<Line> of(std::uint32_t channel, bool out) const {
        const auto at = std::ranges::find_if(lines_, [&](const auto& l) { return l->channel == channel && l->out == out; });
        return at == lines_.end() ? nullptr : *at;
    }

    // Four times a second.
    bool asks(Line& line, std::uint32_t& question) {
        const auto now = std::chrono::steady_clock::now();
        if (now - line.when < std::chrono::milliseconds{250}) return false;
        line.when = now;
        question = line.asked = next_++;
        return true;
    }
    void how_late(std::uint32_t channel, bool out, std::uint32_t question) {
        Written w{out ? get_playback_latency : get_record_latency, question};
        w.number(channel), w.time();
        sends(kNone, w.all());
    }
    static void is_late(Line& line, Read& r) {
        const auto sink = r.microseconds(), source = r.microseconds();
        r.truth(), r.time(), r.time();
        const auto written = r.place(), read = r.place();
        if (!r.ok()) return;
        const auto held = static_cast<std::uint64_t>(std::max<std::int64_t>(written - read, 0)) / line.format.frame_bytes();
        const auto more = std::min<std::uint64_t>(line.out ? sink : source, 60'000'000) * line.format.rate / 1'000'000;
        line.delay = static_cast<std::uint32_t>(std::min<std::uint64_t>(held + more, 60ull * line.format.rate));
    }

    std::string                        place_;
    link::Held                         connection_;
    std::mutex                         sending_, mutex_;    // the first is taken alone
    std::condition_variable            changed_;
    bool                               over_ { true };
    std::uint32_t                      next_ { 1 };
    std::map<std::uint32_t, Answer>    answers_;
    std::vector<std::shared_ptr<Line>> lines_;
    std::string                        sink_;      // the default one
    std::shared_ptr<Needs>             needs_ { std::make_shared<Needs>(Needs::users()) };
    std::jthread                       reads_;
};

}  // namespace

std::vector<std::string> server_places() {
    std::vector<std::string> out;
    if (const auto* const said = std::getenv("PULSE_SERVER"); said && *said) {
        // Several, a space between; each may begin with the machine it is for.
        for (const auto part : std::string_view{said} | std::views::split(' ')) {
            std::string_view one{part.begin(), part.end()};
            if (one.starts_with('{')) one = one.substr(std::min(one.find('}'), one.size() - 1) + 1);
            if (one.starts_with("unix:")) one.remove_prefix(5);
            if (one.starts_with('/')) out.emplace_back(one);
        }
        return out;
    }
    if (const auto* const at = std::getenv("PULSE_RUNTIME_PATH"); at && *at) out.push_back(std::format("{}/native", at));
    if (const auto* const at = std::getenv("XDG_RUNTIME_DIR"); at && *at) out.push_back(std::format("{}/pulse/native", at));
    out.emplace_back("/run/pulse/native");    // one for the whole system
    return out;
}

std::unique_ptr<Backend> by_server(std::vector<std::string> places) {
    for (auto& place : places)
        if (auto server = Server::at(std::move(place))) return server;
    return nullptr;
}

}  // namespace openhal::audio
