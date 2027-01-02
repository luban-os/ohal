// Streams of any form on an endpoint of one: nothing is lost, nothing is added that can be heard, and a stream ends where it is let go.
import std;
import mcpplibs.mtest;
import openhal.audio.mix;

using namespace mcpplibs::mtest;
using namespace openhal::audio;

namespace {

constexpr double kPi = std::numbers::pi;

std::vector<float> tone(double hertz, std::uint32_t rate, std::size_t frames, std::uint32_t channels = 1, float loud = .5f) {
    std::vector<float> out(frames * channels);
    for (std::size_t i = 0; i < frames; ++i)
        for (std::uint32_t c = 0; c < channels; ++c) out[i * channels + c] = loud * static_cast<float>(std::sin(2 * kPi * hertz * double(i) / rate));
    return out;
}

// How loud a tone is in `sound`, and how loud everything else is.
std::pair<double, double> heard(std::span<const float> sound, double hertz, std::uint32_t rate) {
    double s = 0, c = 0, all = 0;
    for (std::size_t i = 0; i < sound.size(); ++i) {
        const double a = 2 * kPi * hertz * double(i) / rate;
        s += sound[i] * std::sin(a), c += sound[i] * std::cos(a);
    }
    const double n = double(sound.size());
    s *= 2 / n, c *= 2 / n;
    for (std::size_t i = 0; i < sound.size(); ++i) {
        const double a = 2 * kPi * hertz * double(i) / rate, d = sound[i] - s * std::sin(a) - c * std::cos(a);
        all += d * d;
    }
    return {std::hypot(s, c), std::sqrt(2 * all / n)};
}

// A program that plays what it is given, and is recorded for.
struct Program final : Moves {
    Format                     format;
    std::vector<std::byte>     sound;
    std::size_t                at { 0 };
    std::vector<std::byte>     taken;
    std::uint32_t              delay { 0 };
    std::optional<std::string> failed;
    void play(std::span<std::byte> into, std::uint32_t d) override {
        const auto n = std::min(into.size(), sound.size() - at);
        std::memcpy(into.data(), sound.data() + at, n);
        std::ranges::fill(into.subspan(n), std::byte{0});
        at += n, delay = d;
    }
    void recorded(std::span<const std::byte> from, std::uint32_t d) override { taken.insert(taken.end(), from.begin(), from.end()), delay = d; }
    void fails(std::string reason) override { failed = std::move(reason); }
    std::uint32_t lies { 1024 };
    std::uint32_t may_lie() const override { return lies; }
    std::uint32_t there() const override { return static_cast<std::uint32_t>((sound.size() - at) / format.frame_bytes()); }
};
std::shared_ptr<Program> plays(std::span<const float> sound, Format format) {
    auto p = std::make_shared<Program>();
    p->format = format;
    const auto b = std::as_bytes(sound);
    p->sound.assign(b.begin(), b.end());
    return p;
}

}  // namespace

UTest Mix__ARateIsMadeAnother{"Mix.ARateIsMadeAnother", tag{"audio"}, clause{"HAL-AUDIO-MIX"}, [] {
    for (const auto& [from, to] : {std::pair{44100u, 48000u}, {48000u, 44100u}, {8000u, 48000u}, {192000u, 48000u}, {48000u, 16000u}, {48000u, 48000u}}) {
        Resampler r{from, to, 1};
        const double hertz = 997;
        const auto in = tone(hertz, from, from);
        std::vector<float> out;
        std::mt19937 dice{7};
        for (std::size_t at = 0; at < in.size();) {
            const std::size_t want = 1 + dice() % 700;
            const auto lacks = r.lacks(want);
            if (at + lacks > in.size()) break;
            r.give(std::span(in).subspan(at, lacks));
            at += lacks;
            expect(r.lacks(want) == 0u && r.there() >= want) << from << " to " << to;
            std::vector<float> piece(want);
            r.take(piece);
            out.insert(out.end(), piece.begin(), piece.end());
        }
        expect(out.size() > to - 2000u && out.size() <= to + 1u) << out.size();
        const auto middle = std::span(out).subspan(to / 10, to / 10 * 8);
        const auto [loud, rest] = heard(middle, hertz, to);
        expect(std::abs(loud - .5) < .003) << from << " to " << to << ": " << loud;
        expect(rest < .5 / 1000) << from << " to " << to << ": " << rest;    // 60 dB beneath
    }
    // What the lower rate cannot hold is not folded back into what is heard.
    Resampler r{48000, 16000, 1};
    r.give(tone(11000, 48000, 48000));
    std::vector<float> out(r.there());
    r.take(out);
    const auto middle = std::span(out).subspan(2000, 12000);
    expect(std::ranges::max(middle) < .5f / 500) << std::ranges::max(middle);
}};

UTest Mix__ChannelsGoWhereTheyAreHeard{"Mix.ChannelsGoWhereTheyAreHeard", tag{"audio"}, clause{"HAL-AUDIO-MIX"}, [] {
    const auto of = [](std::vector<float> in, std::uint32_t from, std::uint32_t to) {
        std::vector<float> out(in.size() / from * to);
        spread(in, from, out, to);
        return out;
    };
    expect(of({.5f}, 1, 2) == std::vector{.5f, .5f});
    expect(of({.5f}, 1, 4) == std::vector{.5f, .5f, 0.f, 0.f});
    expect(of({.2f, .4f}, 2, 1) == std::vector{.3f});
    expect(of({.2f, .4f}, 2, 3) == std::vector{.2f, .4f, 0.f});
    expect(of({.1f, .2f, .3f, .4f}, 4, 6) == std::vector{.1f, .2f, 0.f, 0.f, .3f, .4f}) << "what is behind stays there";
    expect(of({.1f, .2f, .3f, .4f, .5f, .6f}, 6, 8) == std::vector{.1f, .2f, .3f, .4f, .5f, .6f, 0.f, 0.f});
    const auto six = of({1, 1, 1, 1, 1, 1}, 6, 2);
    expect(std::abs(six[0] - 1) < 1e-5 && std::abs(six[1] - 1) < 1e-5);
    const auto centre = of({0, 0, 1, 0, 0, 0}, 6, 2);
    expect(centre[0] > .2f && centre[0] == centre[1]);
}};

UTest Mix__StreamsAreHeardTogether{"Mix.StreamsAreHeardTogether", tag{"audio"}, clause{"HAL-AUDIO-MIX"}, [] {
    const auto mixer = std::make_shared<Mixer>(Direction::output, 48000u, 2u);
    const auto low  = plays(tone(400, 48000, 48000, 2, .3f), {48000, 2, Sample::float32});
    const auto high = plays(tone(3000, 44100, 44100, 1, .3f), {44100, 1, Sample::float32});
    auto a = Mixer::add(mixer, low->format, low), b = Mixer::add(mixer, high->format, high);
    std::vector<float> left;
    for (int i = 0; i < 90; ++i) {
        std::vector<float> piece(960);
        mixer->play(piece, 480);
        for (std::size_t f = 0; f < 480; ++f) left.push_back(piece[2 * f]);
    }
    const auto middle = std::span(left).subspan(4800, 33600);
    expect(std::abs(heard(middle, 400, 48000).first - .3) < .003);
    expect(std::abs(heard(middle, 3000, 48000).first - .3) < .003);
    expect(low->delay == 480u && high->delay > 441u && high->delay < 500u) << high->delay;
    // One that is let go is called no more; what goes on is the other.
    b.reset();
    const auto was = high->at;
    std::vector<float> piece(960);
    mixer->play(piece, 0);
    expect(high->at == was && high.use_count() == 1 && low->at == 91u * 480 * 8);
    // Too loud together: within what there is.
    const auto loud = plays(std::vector<float>(9600, .9f), {48000, 2, Sample::float32}), louder = plays(std::vector<float>(9600, .9f), {48000, 2, Sample::float32});
    a.reset();
    a = Mixer::add(mixer, loud->format, loud), b = Mixer::add(mixer, louder->format, louder);
    mixer->play(piece, 0);
    expect(std::ranges::all_of(piece, [](float v) { return v == 1.f; }));
    mixer->fails("gone");
    expect(loud->failed == "gone" && !low->failed);
    // Who comes after that is told as well.
    const auto late = plays({}, {48000, 2, Sample::float32});
    b = Mixer::add(mixer, late->format, late);
    expect(mixer->failed() && late->failed == "gone");
    // What is no number is silence.
    a.reset(), b.reset();
    // Of two who let another much lie there the least holds, in the endpoint's frames, and for as long as that one is there.
    expect(mixer->may_lie() == 48000u && mixer->there() == 48000u);
    const auto patient = plays(std::vector<float>(44100, .1f), {44100, 1, Sample::float32}), hasty = plays(std::vector<float>(960, .1f), {48000, 2, Sample::float32});
    patient->lies = 8820, hasty->lies = 120;
    a = Mixer::add(mixer, patient->format, patient);
    expect(mixer->may_lie() == 9600u && mixer->there() == 48000u);
    b = Mixer::add(mixer, hasty->format, hasty);
    expect(mixer->may_lie() == 120u && mixer->there() == 480u);
    b.reset();
    expect(mixer->may_lie() == 9600u);
    const auto odd = plays(std::vector<float>(960, std::numeric_limits<float>::quiet_NaN()), {48000, 2, Sample::float32});
    a = Mixer::add(mixer, odd->format, odd);
    mixer->play(piece, 0);
    expect(std::ranges::all_of(piece, [](float v) { return v == 0.f; }));
}};

UTest Mix__OneEndpointIsRecordedForMany{"Mix.OneEndpointIsRecordedForMany", tag{"audio"}, clause{"HAL-AUDIO-MIX"}, [] {
    const auto mixer = std::make_shared<Mixer>(Direction::input, 48000u, 2u);
    const auto same = plays({}, {48000, 2, Sample::float32}), slow = plays({}, {16000, 1, Sample::integer16});
    const auto a = Mixer::add(mixer, same->format, same), b = Mixer::add(mixer, slow->format, slow);
    const auto sound = tone(500, 48000, 48000, 2, .4f);
    for (std::size_t at = 0; at < sound.size(); at += 960) mixer->recorded(std::span(sound).subspan(at, 960), 48);
    expect(same->taken.size() == sound.size() * 4 && std::memcmp(same->taken.data(), sound.data(), same->taken.size()) == 0);
    std::vector<float> got;
    for (std::size_t i = 0; i + 2 <= slow->taken.size(); i += 2) {
        std::int16_t v;
        std::memcpy(&v, &slow->taken[i], 2);
        got.push_back(static_cast<float>(v) / 32768.f);
    }
    expect(got.size() > 15900u && got.size() <= 16000u) << got.size();
    const auto [loud, rest] = heard(std::span(got).subspan(1600, 12800), 500, 16000);
    expect(std::abs(loud - .4) < .003 && rest < .001) << loud << " " << rest;
}};
