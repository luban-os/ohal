// openhal.codec.provider: a provider of video (openhal §13), but for what encodes and decodes it: that is a `Backend`, one for each way
// to have it. The conversation with the user, and what is asked of memory and of an order, are here.
export module openhal.codec.provider;

import std;
export import openhal.codec;
export import openhal.link;

export namespace openhal::codec {

// A picture on its way: where its pixels lie and its bytes do. An encoder reads the first and writes the second, a decoder the other way.
struct Picture {
    std::uint64_t              number { 0 };
    bool                       whole { false };
    std::span<std::byte>       pixels;
    std::uint32_t              stride { 0 };
    std::span<std::byte>       bytes;              // the room of an encoder; of a decoder a copy nobody else writes, for as long as `holds`
    std::shared_ptr<const void> holds;             // both, until it is answered
    std::function<void()>      read;               // an encoder's to call, from any thread, where it looks at the pixels no more before it answers
};
struct Answer {
    std::uint64_t number { 0 };
    bool          whole { false };
    std::uint32_t bytes { 0 };
    std::string   reason;                          // why not; empty: it is done
};
using Answers = std::function<void(Answer)>;       // from any thread, once for each picture, in their order

// One sequence. What is asked of it is asked from one thread. Once it is let go nobody is answered any more.
class Coder {
public:
    virtual ~Coder() = default;
    virtual void code(Picture picture) = 0;
    virtual void pace(const Pace&) {}
    virtual void lost(std::uint64_t) {}
};

struct Codec {
    openhal::Device  device;
    std::vector<Can> can;                          // `device` of each is the conversation's to say
};
class Backend {
public:
    virtual ~Backend() = default;
    virtual std::vector<Codec> codecs() = 0;
    // `of`: the id of one of them.
    virtual std::expected<std::unique_ptr<Coder>, std::string> open(const std::string& of, const Open& as, Answers answers) = 0;
};

// Several as one, in this order.
std::unique_ptr<Backend> several(std::vector<std::unique_ptr<Backend>> backends);

// A coder with a thread of its own, on which everything it is asked comes, in turn. Whoever asks does not wait.
class InTurn : public Coder {
public:
    explicit InTurn(Answers answers) : answer{std::move(answers)} {}
    void code(Picture picture) final { ask(std::move(picture)); }
    void pace(const Pace& pace) final { ask(pace); }
    void lost(std::uint64_t number) final { ask(Had{number}); }

protected:
    // On that thread alone. A picture may be answered later than this returns, and from another.
    virtual void one(Picture picture) = 0;
    virtual void paced(const Pace&) {}
    virtual void had(std::uint64_t) {}
    // The most derived class calls them: at the end of its constructor, and at the beginning of its destructor.
    void begin();
    void end();

    const Answers answer;

private:
    struct Had { std::uint64_t number; };
    using Asked = std::variant<Picture, Pace, Had>;
    void ask(Asked asked);

    std::mutex                  mutex_;
    std::condition_variable_any changed_;
    std::deque<Asked>           asked_;
    std::jthread                works_;
};

// The conversation with one user, until either side ends it. `parts`: those that were given; none: all.
void serve(std::shared_ptr<link::End> end, Backend& backend, std::span<const std::string> parts = {});
void refuse(link::End& end, std::vector<std::string> reasons);    // in the place of a hello

}  // namespace openhal::codec

module :private;

import openhal.link.talk;

namespace openhal::codec {

using link::Misfit;

namespace {

constexpr std::size_t kUnderWay = 16;              // pictures of one coder that are not answered, at most
constexpr std::size_t kCoders = 32;
constexpr std::uint32_t kMostBytes = 1u << 28;

class Several final : public Backend {
public:
    explicit Several(std::vector<std::unique_ptr<Backend>> all) : all_{std::move(all)} {}
    std::vector<Codec> codecs() override {
        std::vector<Codec> out;
        for (std::size_t i = 0; i < all_.size(); ++i)
            for (auto& c : all_[i]->codecs()) of_[c.device.id] = i, out.push_back(std::move(c));
        return out;
    }
    std::expected<std::unique_ptr<Coder>, std::string> open(const std::string& of, const Open& as, Answers answers) override {
        return all_.at(of_.at(of))->open(of, as, std::move(answers));
    }

private:
    std::vector<std::unique_ptr<Backend>> all_;
    std::map<std::string, std::size_t>    of_;
};

bool lies_within(std::uint64_t memory, std::uint64_t offset, std::uint64_t bytes) { return offset <= memory && bytes <= memory - offset; }

class Conversation {
public:
    Conversation(std::shared_ptr<link::End> end, Backend& backend, std::span<const std::string> given)
        : end_{std::move(end)}, backend_{backend}, codecs_{backend.codecs()}, parts_{has(codecs_), given} {}

    void run() {
        say(link::hello({kInterface}, parts_));
        for (std::uint32_t number = 1; auto& codec : codecs_) {
            std::erase_if(codec.can, [&](const Can& c) { return !parts_.states(c.way == Way::encodes ? part::encode : part::decode); });
            if (!codec.can.empty()) say(provider::There{number, codec.device});
            for (auto& can : codec.can) can.device = number, say(can);
            ++number;
        }
        say(Can{});
        while (!over_) {
            auto received = end_->receive();
            if (!received) break;
            hear(*received);
        }
    }

private:
    static std::vector<std::string> has(std::span<const Codec> codecs) {
        std::vector<std::string> out;
        const auto any = [&](Way way) { return std::ranges::any_of(codecs, [&](const Codec& c) { return std::ranges::contains(c.can, way, &Can::way); }); };
        if (any(Way::encodes)) out.emplace_back(part::encode);
        if (any(Way::decodes)) out.emplace_back(part::decode);
        return out;
    }

    void say(const Message& message) {
        if (!end_->send(encode(message))) over_ = true;
    }

    void hear(link::Received& received) {
        try {
            const auto message = decode(received.bytes);
            if (!message) throw Misfit{message.error()};
            if (wire::handles_of(*message) != received.handles.size()) throw Misfit{"a message came with another number of handles than it says"};
            std::visit([&]<class M>(const M& m) {
                if constexpr (requires { take(m, received.handles); }) take(m, received.handles);
                else if constexpr (requires { take(m); }) take(m);
                else throw Misfit{"a user says no such message"};
            }, *message);
        } catch (const Misfit& misfit) {
            say(provider::Ended{misfit.reason});
            over_ = true;
        }
    }

    struct Sequence {
        Open                                      open;
        std::uint64_t                             last { 0 };
        std::shared_ptr<std::atomic<std::size_t>> under_way { std::make_shared<std::atomic<std::size_t>>(0) };
        std::unique_ptr<Coder>                    coder;
    };

    void take(const provider::Memory& m, std::vector<link::Held>& handles) { memories_.take(m, handles, link::Memories::Use::writes); }
    void take(const provider::Forget& f) { memories_.forget(f); }
    void take(const Open& o) {
        if (coders_.contains(o.coder)) throw Misfit{std::format("a coder has the number {} already", o.coder)};
        const auto no = [&](std::string why) { say(Closed{o.coder, std::move(why)}); };
        if (!parts_.states(o.way == Way::encodes ? part::encode : part::decode)) return no(o.way == Way::encodes ? "encoding was not given" : "decoding was not given");
        if (!taken(o)) return no("no coder is of such pictures, or of this pace");
        if (coders_.size() >= kCoders) return no("there are too many coders");
        std::string why = o.device == 0 ? std::format("nothing here {} {} pictures of this kind and size", o.way == Way::encodes ? "makes" : "reads", o.form) : std::string{"the codec is not there, or does not do this"};
        Sequence sequence{.open = o};
        for (const bool hardware : {true, false}) {
            for (std::size_t i = 0; i < codecs_.size() && !sequence.coder; ++i) {
                if (o.device != 0 && o.device != i + 1) continue;
                const auto can = std::ranges::find_if(codecs_[i].can, [&](const Can& c) {
                    return c.hardware == hardware && c.form == o.form && c.way == o.way && (c.kinds & o.kind) != 0 && o.width <= c.width && o.height <= c.height;
                });
                if (can == codecs_[i].can.end()) continue;
                auto made = backend_.open(codecs_[i].device.id, o, [this, id = o.coder, under_way = sequence.under_way](Answer a) {
                    --*under_way;
                    end_->send(encode(Coded{id, a.number, a.whole, a.bytes, std::move(a.reason)}));
                });
                if (made) sequence.coder = *std::move(made);
                else why = std::move(made.error());
            }
        }
        if (!sequence.coder) return no(std::move(why));
        coders_.emplace(o.coder, std::move(sequence));
    }
    void take(const Code& c) {
        const auto at = coders_.find(c.coder);
        if (at == coders_.end()) return;           // one that is closed meanwhile is no fault of the user's
        auto& s = at->second;
        if (c.number <= s.last) throw Misfit{"the numbers of a coder's pictures rise"};
        s.last = c.number;
        auto pixels = memories_.at(c.picture.memory), bytes = memories_.at(c.data.memory);
        const auto least = std::uint64_t{s.open.width} * 4;
        if (c.stride < least || c.stride % 4 != 0 || c.stride > 1u << 20 || c.picture.offset % 4 != 0
            || !lies_within(pixels->size(), c.picture.offset, std::uint64_t{c.stride} * (s.open.height - 1) + least))
            throw Misfit{std::format("a picture does not lie within memory {}", c.picture.memory)};
        if (c.bytes == 0 || c.bytes > kMostBytes || !lies_within(bytes->size(), c.data.offset, c.bytes)) throw Misfit{std::format("a picture's bytes do not lie within memory {}", c.data.memory)};
        if (*s.under_way >= kUnderWay) return say(Coded{c.coder, c.number, false, 0, "too many pictures of this coder are under way"});
        ++*s.under_way;
        Picture picture{.number = c.number, .whole = c.whole, .pixels = pixels->bytes().subspan(c.picture.offset, std::uint64_t{c.stride} * (s.open.height - 1) + least), .stride = c.stride};
        const auto there = bytes->bytes().subspan(c.data.offset, c.bytes);
        if (s.open.way == Way::encodes) {
            picture.bytes = there;
            picture.holds = std::make_shared<std::array<std::shared_ptr<link::Shared>, 2>>(std::array{pixels, bytes});
            picture.read  = [this, of = Read{c.coder, c.number}] { end_->send(encode(of)); };
        } else {
            // What is read as a sequence does not change while it is.
            struct Own { std::shared_ptr<link::Shared> pixels; std::vector<std::byte> bytes; };
            auto own = std::make_shared<Own>(pixels, std::vector<std::byte>{there.begin(), there.end()});
            picture.bytes = own->bytes;
            picture.holds = std::move(own);
        }
        s.coder->code(std::move(picture));
    }
    void take(const Repace& r) {
        if (!r.pace.taken()) throw Misfit{"there is no such pace"};
        if (const auto at = coders_.find(r.coder); at != coders_.end()) at->second.coder->pace(r.pace);
    }
    void take(const Lost& l) { if (const auto at = coders_.find(l.coder); at != coders_.end() && at->second.open.way == Way::encodes) at->second.coder->lost(l.number); }
    void take(const Close& c) { coders_.erase(c.coder); }

    std::shared_ptr<link::End>        end_;
    Backend&                          backend_;
    std::vector<Codec>                codecs_;
    link::Parts                       parts_;
    link::Memories                    memories_;
    std::atomic<bool>                 over_ { false };
    std::map<std::uint32_t, Sequence> coders_;     // last: nobody answers once they are gone
};

}  // namespace

void InTurn::ask(Asked asked) {
    {
        const std::lock_guard held{mutex_};
        asked_.push_back(std::move(asked));
    }
    changed_.notify_all();
}

void InTurn::begin() {
    works_ = std::jthread{[this](std::stop_token over) {
        while (true) {
            std::unique_lock held{mutex_};
            if (!changed_.wait(held, over, [this] { return !asked_.empty(); }) || over.stop_requested()) return;
            auto asked = std::move(asked_.front());
            asked_.pop_front();
            held.unlock();
            if (auto* picture = std::get_if<Picture>(&asked)) one(std::move(*picture));
            else if (const auto* pace = std::get_if<Pace>(&asked)) paced(*pace);
            else had(std::get<Had>(asked).number);
        }
    }};
}
void InTurn::end() {
    works_.request_stop();
    if (works_.joinable()) works_.join();
}

std::unique_ptr<Backend> several(std::vector<std::unique_ptr<Backend>> backends) { return std::make_unique<Several>(std::move(backends)); }
void serve(std::shared_ptr<link::End> end, Backend& backend, std::span<const std::string> parts) { Conversation{std::move(end), backend, parts}.run(); }
void refuse(link::End& end, std::vector<std::string> reasons) { end.send(encode(provider::Refused{std::move(reasons)})); }

}  // namespace openhal::codec
