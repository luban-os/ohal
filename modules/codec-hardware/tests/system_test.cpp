// The hardware of this system, where it has some: each form it says it does, and how long a picture of 3840 by 2160 takes.
import std;
import mcpplibs.mtest;
import openhal.codec.system;
import openhal.codec.testing;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::codec;
using namespace openhal::codec::testing;
using namespace std::chrono_literals;

namespace {
double ms(std::chrono::steady_clock::duration d) { return std::chrono::duration<double, std::milli>{d}.count(); }
double share(std::vector<double> all, double of) { return std::ranges::sort(all), all.empty() ? 0 : all[static_cast<std::size_t>(static_cast<double>(all.size() - 1) * of)]; }
}  // namespace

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

// OPENHAL_TEST_MEASURE: pictures a second, and how many of them. Written down, not judged.
UTest CodecHardware__HowLongAPictureTakes{"CodecHardware.HowLongAPictureTakes", tag{"codec"}, tag{"hardware"}, clause{"HAL-CODEC"}, [] {
    const auto* const asked = std::getenv("OPENHAL_TEST_MEASURE");
    if (!asked || !*asked) return skip("OPENHAL_TEST_MEASURE says how many pictures a second");
    auto has = hardware();
    if (!has) return skip(has.error());
    Room room{[&has](std::shared_ptr<link::End> end) { serve(std::move(end), **has); }};
    const auto rate = static_cast<std::uint32_t>(std::atoi(asked));
    const std::uint32_t kWidth = std::getenv("W") ? 1280 : 3840, kHeight = std::getenv("W") ? 720 : 2160, kStride = kWidth * 4;
    const int kPictures = std::getenv("SHORT") ? 130 : 360;
    for (const auto shows : {Shows::page, Shows::film}) {
        std::vector<std::vector<std::byte>> drawn;
        for (int i = 0; i < 24; ++i) draw(drawn.emplace_back(std::size_t{kStride} * kHeight), kStride, kWidth, kHeight, i * 2, shows);
        for (const std::string form : {"hevc", "h264", "av1"}) {
            if (!room.video->does(Way::encodes, form, codec::kind::halved, kWidth, kHeight) || !room.video->does(Way::decodes, form, codec::kind::halved, kWidth, kHeight)) continue;
            Pair pair{room, {.form = form, .width = kWidth, .height = kHeight, .pace = {.rate = rate * 1000, .bits = std::getenv("NOBITS") ? 0u : 80'000'000, .quality = 80}}};
            using Clock = std::chrono::steady_clock;
            std::vector<Clock::time_point> began(kPictures + 1), coded(kPictures + 1), shown(kPictures + 1);
            std::atomic<std::size_t> bytes = 0;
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
            std::println("{} {}: {} of {} in {:.0f} ms ({:.0f} a second), {} not encoded; from the copy on, encoded after {:.1f} ms (99 %: {:.1f}), shown after {:.1f} ms (99 %: {:.1f}); {:.0f} KB a picture", form,
                         shows == Shows::page ? "page" : "film", last.load(), kPictures, ms(took), static_cast<double>(last) * 1000 / ms(took), failed, share(encoding, .5), share(encoding, .99), share(whole, .5), share(whole, .99),
                         static_cast<double>(bytes) / kPictures / 1000);
            expect(lacked == 0);
        }
    }
}};
