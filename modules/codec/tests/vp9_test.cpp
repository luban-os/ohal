// Video by a program: what is encoded is decoded as it was, whatever is asked between.
import std;
import mcpplibs.mtest;
import openhal.codec.testing;
import openhal.conformance;
import openhal.conformance.codec;
import openhal.codec.vp9;

using namespace mcpplibs::mtest;
using namespace openhal;
using namespace openhal::codec;
using namespace openhal::codec::testing;
using namespace std::chrono_literals;

namespace {
std::function<void(std::shared_ptr<link::End>)> by_vp9(std::vector<std::string> parts = {}) {
    return [parts = std::move(parts)](std::shared_ptr<link::End> end) { serve(std::move(end), *by_program(), parts); };
}
}  // namespace

UTest Codec__AProgramHoldsWhatOpenhalAsks{"Codec.AProgramHoldsWhatOpenhalAsks", tag{"codec"}, clause{"HAL-CODEC"}, [] {
    Harness harness{by_vp9()};
    const auto report = conformance::check_codec(harness);
    for (const auto& line : report.failed) expect(false) << line;
    expect(report.held >= 28) << report.held;
    Harness other{by_vp9()};
    expect(conformance::check_provider<Message>(other, kInterface).ok());
}};

UTest Codec__PicturesAreAsTheyWere{"Codec.PicturesAreAsTheyWere", tag{"codec"}, clause{"HAL-CODEC"}, [] {
    Room room{by_vp9()};
    for (const auto colours : {codec::kind::halved, codec::kind::full}) {
        Pair pair{room, {.form = "vp9", .kind = colours}};
        for (int i = 0; i < 12; ++i) {
            const auto went = pair.go(i);
            expect(went.failed.empty()) << went.failed;
            expect(went.whole == (i == 0)) << i;
            expect(went.alike > (colours == codec::kind::full ? 32 : 26)) << colours << i << went.alike;
        }
    }
}};

UTest Codec__ColoursAreKept{"Codec.ColoursAreKept", tag{"codec"}, clause{"HAL-CODEC"}, [] {
    Room room{by_vp9()};
    Pair pair{room, {.form = "vp9", .width = 640, .height = 384, .pace = {.quality = 95}, .shows = Shows::colours}};
    for (int i = 0; i < 3; ++i) if (const auto went = pair.go(i); i == 2) expect(went.failed.empty() && went.off <= 3) << went.failed << went.off;
}};

UTest Codec__WhatWasLostIsMadeGood{"Codec.WhatWasLostIsMadeGood", tag{"codec"}, clause{"HAL-CODEC"}, [] {
    Room room{by_vp9()};
    Pair pair{room, {.form = "vp9"}};
    expect(pair.go(0).whole && !pair.go(1).whole);
    expect(pair.go(2, {.loses = true}).failed.empty());
    pair.out->lost(2);
    const auto next = pair.go(3);
    expect(next.whole && next.failed.empty()) << next.failed;
    expect(pair.go(4, {.whole = true}).whole) << "one that is asked for whole is";
    // Bytes that are damaged make nothing worse than that picture and those upon it.
    if (!pair.go(5, {.spoils = true}).failed.empty()) expect(!pair.go(6).failed.empty()) << "what refers to it is none either";
    expect(pair.go(7, {.whole = true}).failed.empty());
}};

UTest Codec__AskedForWhatItIsNot{"Codec.AskedForWhatItIsNot", tag{"codec"}, clause{"HAL-CODEC"}, [] {
    Room room{by_vp9({"decode"})};
    expect(room.video->parts() == std::vector<std::string>{"decode"}) << "what was not given is not stated";
    expect(!room.video->does(Way::encodes, "vp9", codec::kind::halved, 320, 240) && room.video->does(Way::decodes, "vp9", codec::kind::halved, 320, 240) == false);
    for (const auto& wish : {client::Video::Wish{.way = Way::encodes, .form = "vp9", .width = 320, .height = 240}, client::Video::Wish{.way = Way::decodes, .form = "nobody's", .width = 320, .height = 240}}) {
        const auto one = room.video->coder(wish);
        expect(one.has_value());
        for (int i = 0; i < 200 && !(*one)->closed(); ++i) std::this_thread::sleep_for(5ms);
        expect((*one)->closed().has_value());
    }
    expect(!room.video->coder({.form = "vp9", .width = 321, .height = 240})) << "a picture with half a colour";
}};

UTest Codec__APaceIsKept{"Codec.APaceIsKept", tag{"codec"}, clause{"HAL-CODEC"}, [] {
    Room room{by_vp9()};
    Pair pair{room, {.form = "vp9", .width = 640, .height = 360, .pace = {.rate = 30'000, .bits = 1'000'000, .quality = 60}}};
    std::size_t bytes = 0, most = 0;
    for (int i = 0; i < 60; ++i) {
        const auto went = pair.go(i);
        expect(went.failed.empty()) << went.failed;
        if (i >= 15) bytes += went.bytes, most = std::max(most, went.bytes);
    }
    expect(bytes * 8 / 1.5 < 1.6e6) << bytes;
    expect(most < 5 * 1'000'000 / 8 / 30) << most;
}};

// Bytes that say they are a picture of 65,536 by 65,536 are none, whatever kind of picture they say it is: nothing is made room for.
UTest Codec__APictureOfAnotherSizeIsNone{"Codec.APictureOfAnotherSizeIsNone", tag{"codec"}, clause{"HAL-CODEC"}, [] {
    struct Writes {
        std::vector<std::byte> out;
        int                    at { 0 };
        void put(std::uint32_t value, int count) {
            for (int i = count - 1; i >= 0; --i, ++at) {
                if (at % 8 == 0) out.push_back({});
                out.back() |= static_cast<std::byte>((value >> i & 1) << (7 - at % 8));
            }
        }
    };
    // One that refers to those before it, and one that stands alone without being a key picture.
    Writes refers, alone;
    refers.put(2, 2), refers.put(0, 3), refers.put(1, 1), refers.put(1, 1), refers.put(0, 1), refers.put(0, 2), refers.put(0, 8 + 12 + 3), refers.put(0xffff'ffff, 32);
    alone.put(2, 2), alone.put(0, 3), alone.put(1, 1), alone.put(0, 2), alone.put(1, 1), alone.put(0, 2), alone.put(0x498342, 24), alone.put(1, 8), alone.put(0xffff'ffff, 32);
    for (auto* const one : {&refers, &alone}) {
        one->out.resize(one->out.size() + 200, std::byte{0x55});
        Room room{by_vp9()};
        auto encodes = room.video->coder({.way = Way::encodes, .form = "vp9", .width = 320, .height = 240});
        auto decodes = room.video->coder({.way = Way::decodes, .form = "vp9", .width = 320, .height = 240});
        expect(fatal(encodes.has_value() && decodes.has_value()));
        const auto done = [](client::Coder& coder) {
            for (int i = 0; i < 1000; ++i, std::this_thread::sleep_for(5ms))
                if (auto it = coder.done()) return it;
            return coder.done();
        };
        const auto gives = [&](std::span<const std::byte> bytes) {
            const auto place = (*decodes)->place();
            expect(fatal(place.has_value()));
            std::ranges::copy(bytes, place->bytes.begin());
            (*decodes)->give(*place, static_cast<std::uint32_t>(bytes.size()));
            return done(**decodes);
        };
        // A picture is decoded first, which the other then refers to.
        const auto place = (*encodes)->place();
        expect(fatal(place.has_value()));
        (*encodes)->give(*place);
        const auto made = done(**encodes);
        expect(fatal(made.has_value() && made->failed.empty()));
        const auto first = gives(made->place.bytes);
        expect(fatal(first.has_value() && first->failed.empty())) << (first ? first->failed : "");
        const auto then = gives(one->out);
        expect(then && then->failed.contains("another size")) << (then ? then->failed : "nothing");
    }
}};
