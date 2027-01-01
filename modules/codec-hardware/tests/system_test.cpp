// The hardware of this system, where it has some: each form it says it does, and how long a picture of 3840 by 2160 takes.
import std;
import mcpplibs.mtest;
import openhal.codec.system;
import openhal.codec.testing;
import openhal.conformance;
import openhal.conformance.codec;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::codec;
using namespace openhal::codec::testing;
using namespace std::chrono_literals;

namespace {
double ms(std::chrono::steady_clock::duration d) { return std::chrono::duration<double, std::milli>{d}.count(); }
double share(std::vector<double> all, double of) { return std::ranges::sort(all), all.empty() ? 0 : all[static_cast<std::size_t>(static_cast<double>(all.size() - 1) * of)]; }
}  // namespace

UTest CodecHardware__HoldsWhatOpenhalAsks{"CodecHardware.HoldsWhatOpenhalAsks", tag{"codec"}, tag{"hardware"}, clause{"HAL-CODEC"}, [] {
    auto has = hardware();
    if (!has) return skip(has.error());
    Harness harness{[&has](std::shared_ptr<link::End> end) { serve(std::move(end), **has); }};
    const auto report = conformance::check_codec(harness);
    for (const auto& line : report.failed) expect(false) << line;
    expect(report.held >= 15) << report.held;
}};

UTest CodecHardware__EachFormItSays{"CodecHardware.EachFormItSays", tag{"codec"}, tag{"hardware"}, clause{"HAL-CODEC"}, [] {
    auto has = hardware();
    if (!has) return skip(has.error());
    Room room{[&has](std::shared_ptr<link::End> end) { serve(std::move(end), **has); }};
    std::set<std::string> forms;
    for (const auto& c : room.video->can()) if (c.way == Way::encodes && room.video->does(Way::decodes, c.form, codec::kind::halved, 1280, 720)) forms.insert(c.form);
    for (const auto& form : forms) {
        Pair pair{room, {.form = form, .width = 1280, .height = 722, .pace = {.rate = 60'000, .quality = 85}}};
        for (int i = 0; i < 10; ++i) {
            const auto went = pair.go(i);
            expect(went.failed.empty() && went.whole == (i == 0) && went.alike > 26) << form << i << went.failed << went.whole << went.alike;
        }
        expect(pair.go(10, {.loses = true}).failed.empty());
        pair.out->lost(10);
        const auto next = pair.go(11);
        expect(next.failed.empty() && next.alike > 26) << form << "after one was lost" << next.failed << next.alike;
        const auto spoilt = pair.go(12, {.spoils = true});
        if (!spoilt.failed.empty()) expect(!pair.go(13).failed.empty());
        expect(pair.go(14, {.whole = true}).failed.empty()) << form << "after one was damaged";
    }
}};

UTest CodecHardware__ColoursAreKept{"CodecHardware.ColoursAreKept", tag{"codec"}, tag{"hardware"}, clause{"HAL-CODEC"}, [] {
    auto has = hardware();
    if (!has) return skip(has.error());
    Room room{[&has](std::shared_ptr<link::End> end) { serve(std::move(end), **has); }};
    for (const auto& c : room.video->can()) {
        if (c.way != Way::encodes) continue;
        for (const auto colours : {codec::kind::halved, codec::kind::full, codec::kind::deep, codec::kind::deep_full}) {
            if ((c.kinds & colours) == 0 || !room.video->does(Way::decodes, c.form, colours, 1280, 768)) continue;
            Pair pair{room, {.form = c.form, .width = 1280, .height = 768, .kind = colours, .pace = {.quality = 95}, .shows = Shows::colours, .device = c.device}};
            Pair::Went went;
            for (int i = 0; i < 3; ++i) went = pair.go(i);
            expect(went.failed.empty() && went.off <= (colours >= codec::kind::deep ? 12 : 3)) << c.form << "by" << room.video->codecs().at(c.device - 1).name << "kind" << colours << went.failed << went.off;
        }
    }
}};

// OPENHAL_TEST_MADE: a directory with sequences others made, each picture after its length in four bytes, and OPENHAL_TEST_MAKE: one in
// which this system's are written down. So that what one maker's hardware encodes is seen to be decoded by another's.
UTest CodecHardware__WhatOthersMade{"CodecHardware.WhatOthersMade", tag{"codec"}, tag{"hardware"}, clause{"HAL-CODEC"}, [] {
    const auto *const made = std::getenv("OPENHAL_TEST_MADE"), *const make = std::getenv("OPENHAL_TEST_MAKE");
    if (!made && !make) return skip("OPENHAL_TEST_MADE says where there are sequences of others");
    auto has = hardware();
    if (!has) return skip(has.error());
    Room room{[&has](std::shared_ptr<link::End> end) { serve(std::move(end), **has); }};
    using Clock = std::chrono::steady_clock;
    constexpr std::uint32_t kWidth = 3840, kHeight = 2160;
    if (make) {
        const auto out = room.video->coder({.way = Way::encodes, .form = "hevc", .width = kWidth, .height = kHeight, .pace = {.rate = 120'000, .bits = 80'000'000, .quality = 80}}).value_or(nullptr);
        std::ofstream file{std::filesystem::path{make} / (room.video->codecs().front().vendor + ".hevc"), std::ios::binary};
        for (int i = 0; i < 240; ++i) {
            const auto from = out->place(5s);
            if (!expect(from.has_value())) return;
            draw(from->picture, from->stride, kWidth, kHeight, i * 2, i < 120 ? Shows::page : Shows::film);
            out->give(*from);
            const auto one = out->done(5s);
            if (!expect(one && one->failed.empty())) return;
            const auto size = static_cast<std::uint32_t>(one->place.bytes.size());
            file.write(reinterpret_cast<const char*>(&size), 4), file.write(reinterpret_cast<const char*>(one->place.bytes.data()), size);
            out->let_go(one->place);
        }
    }
    if (!made) return;
    for (const auto& entry : std::filesystem::directory_iterator{made}) {
        std::ifstream file{entry.path(), std::ios::binary};
        std::vector<std::vector<char>> pictures;
        for (std::uint32_t size; file.read(reinterpret_cast<char*>(&size), 4) && size < 1u << 28;) file.read(pictures.emplace_back(size).data(), size);
        const auto in = room.video->coder({.way = Way::decodes, .form = entry.path().extension().string().substr(1), .width = kWidth, .height = kHeight}).value_or(nullptr);
        if (!in) continue;
        std::vector<Clock::time_point> given(pictures.size() + 1);
        std::vector<double> took;
        std::string failed;
        double worst = 99;
        std::atomic<std::size_t> seen = 0;
        std::jthread end{[&](std::stop_token over) {
            while (!over.stop_requested()) {
                const auto one = in->done(100ms);
                if (!one) continue;
                took.push_back(ms(Clock::now() - given[one->number]));
                if (!one->failed.empty()) failed = one->failed;
                in->let_go(one->place), ++seen;
            }
        }};
        const auto from = Clock::now();
        for (std::size_t i = 0; i < pictures.size(); ++i) {
            std::this_thread::sleep_until(from + std::chrono::nanoseconds{1'000'000'000 * i / 120});
            const auto to = in->place(5s);
            if (!expect(to.has_value())) return;
            std::memcpy(to->bytes.data(), pictures[i].data(), pictures[i].size());
            given[i + 1] = Clock::now();
            in->give(*to, static_cast<std::uint32_t>(pictures[i].size()));
        }
        for (int i = 0; i < 300 && seen < pictures.size(); ++i) std::this_thread::sleep_for(10ms);
        const auto all = ms(Clock::now() - from);
        end.request_stop(), end.join();
        // Once more, the last of each half looked at.
        const auto again = room.video->coder({.way = Way::decodes, .form = entry.path().extension().string().substr(1), .width = kWidth, .height = kHeight}).value_or(nullptr);
        std::vector<std::byte> pixels(std::size_t{kWidth} * 4 * kHeight);
        for (std::size_t i = 0; i < pictures.size(); ++i) {
            const auto to = again->place(5s);
            if (!to) break;
            std::memcpy(to->bytes.data(), pictures[i].data(), pictures[i].size());
            again->give(*to, static_cast<std::uint32_t>(pictures[i].size()));
            const auto one = again->done(5s);
            if (!one) break;
            if (i % 40 == 39) {
                draw(pixels, std::size_t{kWidth} * 4, kWidth, kHeight, static_cast<int>(i) * 2, i < 120 ? Shows::page : Shows::film);
                worst = std::min(worst, alike({.picture = pixels, .stride = kWidth * 4}, one->place, kWidth, kHeight));
            }
            again->let_go(one->place);
        }
        std::println("{}: {} of {} decoded, {:.0f} a second; {:.1f} ms each (99 %: {:.1f}); at the worst {:.1f} dB {}", entry.path().filename().string(), seen.load(), pictures.size(), static_cast<double>(seen) * 1000 / all, share(took, .5),
                     share(took, .99), worst, failed);
        expect(failed.empty() && seen == pictures.size() && worst > 24) << entry.path().string() << failed << worst;
    }
}};

// OPENHAL_TEST_MEASURE: pictures a second, and how many of them. Written down, not judged.
UTest CodecHardware__HowLongAPictureTakes{"CodecHardware.HowLongAPictureTakes", tag{"codec"}, tag{"hardware"}, clause{"HAL-CODEC"}, [] {
    const auto* const asked = std::getenv("OPENHAL_TEST_MEASURE");
    if (!asked || !*asked) return skip("OPENHAL_TEST_MEASURE says how many pictures a second");
    auto has = hardware();
    if (!has) return skip(has.error());
    Room room{[&has](std::shared_ptr<link::End> end) { serve(std::move(end), **has); }};
    const auto rate = static_cast<std::uint32_t>(std::atoi(asked));
    constexpr std::uint32_t kWidth = 3840, kHeight = 2160, kStride = kWidth * 4;
    constexpr int kPictures = 360;
    for (const auto& [shows, megabits] : {std::pair{Shows::page, 80}, std::pair{Shows::film, 80}, std::pair{Shows::film, 30}}) {
        std::vector<std::vector<std::byte>> drawn;
        for (int i = 0; i < 24; ++i) draw(drawn.emplace_back(std::size_t{kStride} * kHeight), kStride, kWidth, kHeight, i * 2, shows);
        for (const std::string form : {"hevc", "h264", "av1"}) {
            if (!room.video->does(Way::encodes, form, codec::kind::halved, kWidth, kHeight) || !room.video->does(Way::decodes, form, codec::kind::halved, kWidth, kHeight)) continue;
            Pair pair{room, {.form = form, .width = kWidth, .height = kHeight, .pace = {.rate = rate * 1000, .bits = static_cast<std::uint64_t>(megabits) * 1'000'000, .quality = 80}}};
            using Clock = std::chrono::steady_clock;
            std::vector<Clock::time_point> began(kPictures + 1), coded(kPictures + 1), shown(kPictures + 1);
            std::atomic<std::size_t> bytes = 0, most = 0;
            int lacked = 0, failed = 0;
            std::jthread middle{[&] {
                for (int i = 0; i < kPictures;) {
                    const auto one = pair.out->done(5s);
                    if (!one) return;
                    ++i, coded[one->number] = Clock::now();
                    if (one->failed.empty()) {
                        const auto to = pair.in->place(5s);
                        if (!to) return;
                        std::ranges::copy(one->place.bytes, to->bytes.begin());
                        bytes += one->place.bytes.size();
                        if (i > 30) most = std::max(most.load(), one->place.bytes.size());
                        pair.in->give(*to, static_cast<std::uint32_t>(one->place.bytes.size()));
                    } else ++failed;
                    pair.out->let_go(one->place);
                }
            }};
            std::atomic<std::uint64_t> last = 0;
            std::jthread end{[&](std::stop_token over) {
                while (!over.stop_requested())
                    if (const auto one = pair.in->done(100ms)) shown[one->number] = Clock::now(), last = one->number, pair.in->let_go(one->place);
            }};
            const auto from = Clock::now();
            for (int i = 0; i < kPictures; ++i) {
                std::this_thread::sleep_until(from + std::chrono::nanoseconds{std::uint64_t{1'000'000'000} * i / rate});
                const auto to = pair.out->place(2s);
                if (!to) { ++lacked; break; }
                const auto at = Clock::now();
                std::memcpy(to->picture.data(), drawn[i % 24].data(), drawn[0].size());
                began[i + 1] = at;
                pair.out->give(*to);
            }
            middle.join();
            for (int i = 0; i < 200 && last + failed < kPictures; ++i) std::this_thread::sleep_for(10ms);
            const auto took = Clock::now() - from;
            end.request_stop(), end.join();
            std::vector<double> encoding, whole;
            for (int i = 30; i <= kPictures; ++i) {
                if (coded[i] > began[i]) encoding.push_back(ms(coded[i] - began[i]));
                if (shown[i] > began[i]) whole.push_back(ms(shown[i] - began[i]));
            }
            std::println("{} {} at {} Mbit/s: {} of {} in {:.0f} ms ({:.0f} a second), {} not encoded; from the copy on, encoded after {:.1f} ms (99 %: {:.1f}), shown after {:.1f} ms (99 %: {:.1f}); {:.0f} KB a picture, {:.0f} at the most", form,
                         shows == Shows::page ? "page" : "film", megabits, last.load(), kPictures, ms(took), static_cast<double>(last) * 1000 / ms(took), failed, share(encoding, .5), share(encoding, .99), share(whole, .5), share(whole, .99),
                         static_cast<double>(bytes) / kPictures / 1000, static_cast<double>(most) / 1000);
            expect(lacked == 0);
        }
    }
}};
