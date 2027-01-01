// openhal.client.video: a program's side of a provider of video (openhal §13): what it encodes and decodes, and coders, whose pictures
// lie in places both sides map.
export module openhal.client.video;

import std;
export import openhal.codec;
export import openhal.client.user;

export namespace openhal::client {

class Coder;

class Video : public User, public std::enable_shared_from_this<Video> {
public:
    // The provider OPENHAL_CODEC names, or `openhal-codec` (§3.5).
    // `woken` is called, on a thread of its own, when something has come.
    static std::expected<std::shared_ptr<Video>, std::string> open(std::function<void()> woken = {}, std::span<const std::string> words = {});
    static std::expected<std::shared_ptr<Video>, std::string> at(link::Provider provider, std::function<void()> woken = {});
    ~Video() { leave(); }

    const std::vector<Device>& codecs() const { return codecs_; }
    const std::vector<codec::Can>& can() const { return can_; }
    // Whether there is one for such pictures, and whether it is hardware.
    std::optional<bool> does(codec::Way way, std::string_view form, std::uint32_t kind, std::uint32_t width, std::uint32_t height) const;

    struct Wish {
        codec::Way    way { codec::Way::encodes };
        std::string   form { codec::form::hevc };
        std::uint32_t kind { codec::kind::halved }, width { 0 }, height { 0 };
        codec::Pace   pace;
        std::uint32_t places { 4 };             // for pictures that are made, under way or looked at, at a time
        std::uint32_t device { 0 };             // 0: any
    };
    std::expected<std::shared_ptr<Coder>, std::string> coder(const Wish& wish);
    bool say(const codec::Message& message) { return post(codec::encode(message)); }

private:
    friend class Coder;
    struct Coding {
        std::deque<codec::Coded>   done;
        std::uint64_t              read { 0 };             // the last picture that is not looked at any more
        std::optional<std::string> closed;
    };
    Video(link::Provider provider, std::function<void()> woken) : User{std::move(provider), [this] { hear(); }}, woken_{std::move(woken)} {}
    void hear();

    mutable std::mutex              mutex_;
    std::condition_variable         changed_;
    bool                            met_ { false }, told_ { false };
    std::vector<Device>             codecs_;
    std::vector<codec::Can>         can_;
    std::map<std::uint32_t, Coding> coders_;
    std::uint32_t                   next_ { 1 };
    std::function<void()>           woken_;
};

// One thread gives pictures, and one takes them.
class Coder {
public:
    // Where a picture lies, four bytes a pixel, and where its bytes do. Whoever has it has it alone until it is given or let go.
    struct Place {
        std::uint32_t        number { 0 };
        std::span<std::byte> picture;
        std::uint32_t        stride { 0 };
        std::span<std::byte> bytes;
    };
    struct Done {
        std::uint64_t              number { 0 };
        bool                       whole { false };
        Place                      place;               // the caller's now; `bytes` has the length of what was encoded
        std::string                failed;              // why it is not encoded, or not decoded; empty: it is
    };

    ~Coder();
    const Video::Wish& is() const { return wish_; }
    // One nobody uses, waited for so long.
    std::optional<Place> place(std::chrono::nanoseconds most = {});
    // It goes, `bytes` long where it is decoded; its number, greater than the one before.
    std::uint64_t give(const Place& place, std::uint32_t bytes = 0, bool whole = false);
    // The same of a picture that lies in other memory of this provider's, whose stays as it is until it is answered: the place is for its bytes.
    std::uint64_t give(const Place& place, const Memory& memory, std::uint64_t offset, std::uint32_t stride, std::uint32_t bytes = 0, bool whole = false);
    // The places' memory, for another provider that is to read a picture where it lies, and where that is.
    const link::Held& file() const { return memory_->file(); }
    std::uint64_t     file_bytes() const { return memory_->bytes().size(); }
    std::uint64_t     lies(const Place& place) const { return place.number * (pixels_ + room_); }
    std::optional<Done> done(std::chrono::nanoseconds most = {});
    // The last picture an encoder looks at no more: the memory of it and of those before it is the caller's again.
    std::uint64_t read() const;
    void let_go(const Place& place);

    void pace(const codec::Pace& pace) { of_->say(codec::Repace{number_, pace}); }
    void lost(std::uint64_t last) { of_->say(codec::Lost{number_, last}); }
    std::optional<std::string> closed() const;

private:
    friend class Video;
    Coder(std::shared_ptr<Video> of, std::uint32_t number, const Video::Wish& wish, std::shared_ptr<Memory> memory);
    Place at(std::uint32_t place) const;

    std::shared_ptr<Video>                 of_;
    std::uint32_t                          number_;
    Video::Wish                            wish_;
    std::shared_ptr<Memory>                memory_;
    std::uint32_t                          stride_;
    std::uint64_t                          pixels_, room_;         // the bytes of a picture, and the room for what it becomes
    std::vector<bool>                      used_;
    std::map<std::uint64_t, std::uint32_t> under_way_;             // the place of each picture that was given
    std::uint64_t                          last_ { 0 };
};

}  // namespace openhal::client

module :private;

namespace openhal::client {

namespace {
constexpr std::uint64_t kLine = 64, kPage = 4096;
constexpr std::uint64_t up(std::uint64_t v, std::uint64_t to) { return (v + to - 1) / to * to; }
}  // namespace

std::expected<std::shared_ptr<Video>, std::string> Video::open(std::function<void()> woken, std::span<const std::string> words) {
    return link::reach("OPENHAL_CODEC", "openhal-codec", words).and_then([&](link::Provider provider) { return at(std::move(provider), std::move(woken)); });
}

std::expected<std::shared_ptr<Video>, std::string> Video::at(link::Provider provider, std::function<void()> woken) {
    std::shared_ptr<Video> made{new Video{std::move(provider), std::move(woken)}};
    if (auto met = made->meet(); !met) return std::unexpected(met.error());
    {
        const std::lock_guard held{made->mutex_};
        made->met_ = true;
    }
    made->hear();
    std::unique_lock held{made->mutex_};
    made->changed_.wait_for(held, std::chrono::seconds{10}, [&] { return made->told_ || made->ended(); });
    if (!made->told_) return std::unexpected("the provider does not say what it does");
    return made;
}

// On the thread that receives, but for what came before the hello was taken.
void Video::hear() {
    {
        const std::lock_guard held{mutex_};
        if (!met_) return;
        while (const auto received = heard(std::chrono::nanoseconds{0})) {
            const auto message = codec::decode(received->bytes);
            if (!message) continue;
            if (const auto* m = std::get_if<provider::There>(&*message)) codecs_.push_back(m->device);
            else if (const auto* m = std::get_if<codec::Can>(&*message)) m->form.empty() ? void(told_ = true) : can_.push_back(*m);
            else if (const auto* m = std::get_if<codec::Coded>(&*message)) {
                if (const auto at = coders_.find(m->coder); at != coders_.end()) at->second.read = std::max(at->second.read, m->number), at->second.done.push_back(*m);
            } else if (const auto* m = std::get_if<codec::Read>(&*message)) {
                if (const auto at = coders_.find(m->coder); at != coders_.end()) at->second.read = std::max(at->second.read, m->number);
            } else if (const auto* m = std::get_if<codec::Closed>(&*message)) {
                if (const auto at = coders_.find(m->coder); at != coders_.end()) at->second.closed = m->reason;
            }
        }
    }
    changed_.notify_all();
    if (woken_) woken_();
}

std::optional<bool> Video::does(codec::Way way, std::string_view form, std::uint32_t kind, std::uint32_t width, std::uint32_t height) const {
    std::optional<bool> out;
    for (const auto& c : can_)
        if (c.way == way && c.form == form && (c.kinds & kind) != 0 && width <= c.width && height <= c.height) out = out.value_or(false) || c.hardware;
    return out;
}

std::expected<std::shared_ptr<Coder>, std::string> Video::coder(const Wish& wish) {
    const codec::Open open{.coder = [&] { const std::lock_guard held{mutex_}; return next_++; }(), .device = wish.device, .way = wish.way, .form = wish.form,
                           .kind = wish.kind, .width = wish.width, .height = wish.height, .pace = wish.pace};
    if (!codec::taken(open) || wish.places == 0 || wish.places > 16) return std::unexpected("there is no coder of such pictures");
    const auto picture = up(up(std::uint64_t{wish.width} * 4, kLine) * wish.height, kPage), room = up(std::uint64_t{wish.width} * wish.height * 3 / 2 + 65536, kPage);
    auto memory = Memory::share(shared_from_this(), (picture + room) * wish.places);
    if (!memory) return std::unexpected(memory.error());
    {
        const std::lock_guard held{mutex_};
        coders_.emplace(open.coder, Coding{});
    }
    std::shared_ptr<Coder> made{new Coder{shared_from_this(), open.coder, wish, *std::move(memory)}};
    if (!say(open)) return std::unexpected("the provider is gone");
    return made;
}

Coder::Coder(std::shared_ptr<Video> of, std::uint32_t number, const Video::Wish& wish, std::shared_ptr<Memory> memory)
    : of_{std::move(of)}, number_{number}, wish_{wish}, memory_{std::move(memory)}, stride_{static_cast<std::uint32_t>(up(std::uint64_t{wish.width} * 4, kLine))},
      pixels_{up(std::uint64_t{stride_} * wish.height, kPage)}, room_{memory_->bytes().size() / wish.places / kPage * kPage - pixels_}, used_(wish.places) {}

Coder::~Coder() {
    of_->say(codec::Close{number_});
    const std::lock_guard held{of_->mutex_};
    of_->coders_.erase(number_);
}

Coder::Place Coder::at(std::uint32_t place) const {
    const auto from = place * (pixels_ + room_);
    return {place, memory_->bytes().subspan(from, std::uint64_t{stride_} * wish_.height), stride_, memory_->bytes().subspan(from + pixels_, room_)};
}

std::optional<Coder::Place> Coder::place(std::chrono::nanoseconds most) {
    std::unique_lock held{of_->mutex_};
    const auto free = [&] { return std::ranges::find(used_, false); };
    of_->changed_.wait_for(held, most, [&] { return free() != used_.end() || of_->coders_[number_].closed || of_->ended(); });
    const auto at_ = free();
    if (at_ == used_.end()) return std::nullopt;
    *at_ = true;
    return at(static_cast<std::uint32_t>(at_ - used_.begin()));
}

std::uint64_t Coder::give(const Place& place, std::uint32_t bytes, bool whole) { return give(place, *memory_, lies(place), stride_, bytes, whole); }
std::uint64_t Coder::give(const Place& place, const Memory& memory, std::uint64_t offset, std::uint32_t stride, std::uint32_t bytes, bool whole) {
    const auto number = [&] {
        const std::lock_guard held{of_->mutex_};
        under_way_.emplace(++last_, place.number);
        return last_;
    }();
    of_->say(codec::Code{number_, number, whole, {memory.id(), offset}, stride, {memory_->id(), lies(place) + pixels_},
                         wish_.way == codec::Way::encodes ? static_cast<std::uint32_t>(std::min<std::uint64_t>(room_, 1u << 28)) : bytes});
    return number;
}

std::optional<Coder::Done> Coder::done(std::chrono::nanoseconds most) {
    std::unique_lock held{of_->mutex_};
    auto& coding = of_->coders_[number_];
    of_->changed_.wait_for(held, most, [&] { return !coding.done.empty() || coding.closed || of_->ended(); });
    while (!coding.done.empty()) {
        const auto coded = std::move(coding.done.front());
        coding.done.pop_front();
        const auto of = under_way_.extract(coded.number);
        if (of.empty()) continue;
        auto place = at(of.mapped());
        // What a provider says of a length is bounded by the place.
        if (wish_.way == codec::Way::encodes) place.bytes = place.bytes.first(std::min<std::size_t>(coded.bytes, place.bytes.size()));
        return Done{coded.number, coded.whole, place, coded.reason};
    }
    return std::nullopt;
}

void Coder::let_go(const Place& place) {
    {
        const std::lock_guard held{of_->mutex_};
        used_.at(place.number) = false;
    }
    of_->changed_.notify_all();
}

std::uint64_t Coder::read() const {
    const std::lock_guard held{of_->mutex_};
    return of_->coders_[number_].read;
}

std::optional<std::string> Coder::closed() const {
    const std::lock_guard held{of_->mutex_};
    const auto& why = of_->coders_[number_].closed;
    return why ? why : of_->over() ? std::optional<std::string>{"the provider is gone"} : std::nullopt;
}

}  // namespace openhal::client
