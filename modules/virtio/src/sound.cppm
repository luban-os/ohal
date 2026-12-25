// openhal.virtio.sound: a sound device as virtio-snd (virtio 1.2 §5.14; openhal 0.6 §9.19) with one output
// and one input of openhal's samples. The guest's buffers are held until the owner plays them or records into
// them, and given back then, so the guest keeps time by the owner's clock. What the device holds is bounded.
export module openhal.virtio.sound;

import std;
import openhal.machine;
import openhal.virtio;

export namespace openhal::virtio {

class Sound final : public Mmio {
public:
    // The bytes of one buffer at most; a stream holds as many buffers as its queue.
    static constexpr std::size_t kLargestBuffer = 1u << 18;

    explicit Sound(machine::Running running = {});

    // Frames out: fills `into` with whole frames the guest has queued to be played; how many bytes.
    std::size_t play(std::span<std::byte> into);
    // Frames in: gives the guest whole frames recorded; how many bytes it had room for.
    std::size_t record(std::span<const std::byte> from);

private:
    // A buffer of the guest's: the device's copy of what it is to play, or what is recorded into it so far.
    struct Buffer {
        Chain                  chain;
        std::vector<std::byte> bytes;
        std::size_t            done { 0 };
    };
    enum class State { unset, set, prepared, running, stopped };
    struct Stream {
        State              state { State::unset };
        std::deque<Buffer> buffers;
    };

    void serve(std::uint32_t queue) override;
    void reset() override;
    void after() override;

    std::uint32_t control(std::span<const std::byte> asked, std::vector<std::byte>& body);
    std::uint32_t pcm(std::uint32_t code, std::span<const std::byte> asked);
    void          hold(std::uint32_t stream, const Chain& chain);
    // Gives the buffer at the front of a stream back with `status`.
    void          give_back(std::uint32_t stream, std::uint32_t status);
    void          state_to(std::uint32_t stream, State state);

    machine::Running                        running_;
    std::array<Stream, 2>                  streams_;
    std::vector<std::pair<audio::Direction, bool>> told_;    // to be told when `guard_` is released
};

}  // namespace openhal::virtio

module :private;

namespace openhal::virtio {

namespace {

constexpr std::uint32_t kControl = 0, kEvents = 1, kPlayed = 2, kRecorded = 3;
constexpr std::uint32_t kOutput = 0, kInput = 1;    // the streams
// Requests and statuses (virtio 1.2 §5.14.6).
constexpr std::uint32_t kJackInfo = 1, kPcmInfo = 0x100, kSetParameters = 0x101, kPrepare = 0x102, kRelease = 0x103,
                        kStart = 0x104, kStop = 0x105, kChannelMaps = 0x200;
constexpr std::uint32_t kOk = 0x8000, kBad = 0x8001, kNotSupported = 0x8002;
constexpr std::uint8_t  kSigned16 = 5, kAt48000 = 7;
constexpr std::size_t   kTransfer = 4, kStatus = 8, kMostAsked = 64;

std::uint32_t le32(std::span<const std::byte> b, std::size_t at) {
    std::uint32_t v = 0;
    for (std::size_t i = 4; i > 0; --i) v = v << 8 | std::to_integer<std::uint32_t>(b[at + i - 1]);
    return v;
}
void add(std::vector<std::byte>& out, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) out.push_back(static_cast<std::byte>(value >> (8 * i)));
}
std::size_t whole(std::size_t bytes) { return bytes - bytes % machine::kSoundFormat.frame_bytes(); }

}  // namespace

Sound::Sound(machine::Running running) : Mmio("sound", 25, 4, 0), running_(std::move(running)) {
    config_.resize(12);
    config_[4] = std::byte{2};    // two streams; no jack and no map of channels
}

std::uint32_t Sound::control(std::span<const std::byte> asked, std::vector<std::byte>& body) {
    if (asked.size() < 4) return kBad;
    const auto code = le32(asked, 0);
    if (code == kJackInfo || code == kPcmInfo || code == kChannelMaps) {
        if (asked.size() < 16) return kBad;
        const auto first = le32(asked, 4), count = le32(asked, 8), size = le32(asked, 12);
        const std::uint32_t held = code == kPcmInfo ? 2 : 0;
        if (first > held || count > held - first || (count && size < 32)) return kBad;
        for (std::uint32_t stream = first; stream < first + count; ++stream) {
            const auto begin = body.size();
            add(body, 0, 8);    // of no function group, with no feature
            add(body, std::uint64_t{1} << kSigned16, 8);
            add(body, std::uint64_t{1} << kAt48000, 8);
            add(body, stream == kOutput ? 0 : 1, 1);
            add(body, machine::kSoundFormat.channels, 1);
            add(body, machine::kSoundFormat.channels, 1);
            body.resize(begin + std::min<std::size_t>(size, 256));
        }
        return kOk;
    }
    if (code >= kSetParameters && code <= kStop) return pcm(code, asked);
    return kNotSupported;
}

std::uint32_t Sound::pcm(std::uint32_t code, std::span<const std::byte> asked) {
    if (asked.size() < 8 || le32(asked, 4) >= streams_.size()) return kBad;
    const auto id = le32(asked, 4);
    const auto state = streams_[id].state;
    if (code == kSetParameters) {
        if (asked.size() < 24 || state == State::running) return kBad;
        const auto buffer = le32(asked, 8), period = le32(asked, 12), features = le32(asked, 16);
        const auto channels = std::to_integer<std::uint32_t>(asked[20]), format = std::to_integer<std::uint32_t>(asked[21]),
                   rate = std::to_integer<std::uint32_t>(asked[22]);
        if (features || channels != machine::kSoundFormat.channels || format != kSigned16 || rate != kAt48000) return kNotSupported;
        if (!period || period > kLargestBuffer || !buffer || buffer % period) return kBad;
        state_to(id, State::set);
    } else if (code == kPrepare) {
        if (state != State::set && state != State::prepared && state != State::stopped) return kBad;
        state_to(id, State::prepared);
    } else if (code == kStart) {
        if (state != State::prepared && state != State::stopped) return kBad;
        state_to(id, State::running);
    } else if (code == kStop) {
        if (state != State::running) return kBad;
        state_to(id, State::stopped);
    } else {
        if (state != State::prepared && state != State::stopped) return kBad;
        while (!streams_[id].buffers.empty()) give_back(id, kOk);
        state_to(id, State::set);
    }
    return kOk;
}

void Sound::state_to(std::uint32_t id, State state) {
    const bool was = streams_[id].state == State::running, is = state == State::running;
    streams_[id].state = state;
    if (was != is) told_.emplace_back(id == kOutput ? audio::Direction::output : audio::Direction::input, is);
}

// A buffer the guest queued: its header says for which stream, which must be the queue's.
void Sound::hold(std::uint32_t id, const Chain& chain) {
    std::array<std::byte, kTransfer> header{};
    const auto readable = length(chain.readable), writable = length(chain.writable);
    const auto queue = id == kOutput ? kPlayed : kRecorded;
    const std::size_t room = id == kOutput ? readable - std::min(readable, kTransfer) : writable - std::min(writable, kStatus);
    const bool proper = writable >= kStatus && gather(chain, 0, header) == kTransfer && le32(header, 0) == id && room <= kLargestBuffer
                       && streams_[id].state != State::unset;
    Buffer buffer{chain, std::vector<std::byte>(proper ? whole(room) : 0), 0};
    if (proper && id == kOutput) gather(chain, kTransfer, buffer.bytes);
    if (proper) {
        streams_[id].buffers.push_back(std::move(buffer));
        return;
    }
    std::vector<std::byte> status;
    add(status, kBad, 4);
    add(status, 0, 4);
    finish(queue, chain, static_cast<std::uint32_t>(scatter(chain, writable - std::min(writable, kStatus), status)));
}

void Sound::give_back(std::uint32_t id, std::uint32_t status) {
    auto buffer = std::move(streams_[id].buffers.front());
    streams_[id].buffers.pop_front();
    const auto queue = id == kOutput ? kPlayed : kRecorded;
    if (!current(queue, buffer.chain)) return;
    std::size_t waiting = 0;
    for (const auto& other : streams_[id].buffers) waiting += other.bytes.size() - other.done;
    std::vector<std::byte> answer;
    add(answer, status, 4);
    add(answer, waiting, 4);    // the bytes still to go: its latency
    const auto room = length(buffer.chain.writable) - kStatus;
    std::size_t recorded = 0;
    if (id == kInput) recorded = scatter(buffer.chain, 0, std::span(buffer.bytes).first(buffer.done));
    scatter(buffer.chain, room, answer);
    finish(queue, buffer.chain, static_cast<std::uint32_t>(recorded + kStatus));
}

void Sound::serve(std::uint32_t queue) {
    if (queue == kEvents) return;    // nothing happens that the guest is told of
    for (std::uint32_t served = 0; served < kQueueSize; ++served) {
        if (queue != kControl && streams_[queue - kPlayed].buffers.size() >= kQueueSize) return;
        const auto chain = take(queue);
        if (!chain) return;
        if (queue != kControl) {
            hold(queue - kPlayed, *chain);
            continue;
        }
        std::vector<std::byte> asked(std::min(length(chain->readable), kMostAsked));
        gather(*chain, 0, asked);
        std::vector<std::byte> body, response;
        add(response, control(asked, body), 4);
        response.append_range(body);
        finish(queue, *chain, static_cast<std::uint32_t>(scatter(*chain, 0, response)));
    }
}

std::size_t Sound::play(std::span<std::byte> into) {
    const std::scoped_lock held{guard_};
    auto& stream = streams_[kOutput];
    std::size_t played = 0;
    const std::size_t wanted = whole(into.size());
    while (stream.state == State::running && !stream.buffers.empty()) {
        auto& buffer = stream.buffers.front();
        const auto n = std::min(wanted - played, buffer.bytes.size() - buffer.done);
        std::ranges::copy(std::span(buffer.bytes).subspan(buffer.done, n), into.begin() + static_cast<std::ptrdiff_t>(played));
        buffer.done += n;
        played += n;
        if (buffer.done < buffer.bytes.size()) break;
        give_back(kOutput, kOk);
    }
    return played;
}

std::size_t Sound::record(std::span<const std::byte> from) {
    const std::scoped_lock held{guard_};
    auto& stream = streams_[kInput];
    std::size_t taken = 0;
    const std::size_t given = whole(from.size());
    while (taken < given && stream.state == State::running && !stream.buffers.empty()) {
        auto& buffer = stream.buffers.front();
        const auto n = std::min(given - taken, buffer.bytes.size() - buffer.done);
        std::ranges::copy(from.subspan(taken, n), buffer.bytes.begin() + static_cast<std::ptrdiff_t>(buffer.done));
        buffer.done += n;
        taken += n;
        if (buffer.done == buffer.bytes.size()) give_back(kInput, kOk);
    }
    return taken;
}

void Sound::reset() {
    for (std::uint32_t id = 0; id < streams_.size(); ++id) {
        streams_[id].buffers.clear();    // their queues are gone: nothing is given back
        state_to(id, State::unset);
    }
}

void Sound::after() {
    std::vector<std::pair<audio::Direction, bool>> told;
    {
        const std::scoped_lock held{guard_};
        told.swap(told_);
    }
    for (const auto& [direction, running] : told)
        if (running_) running_(direction, running);
}

}  // namespace openhal::virtio
