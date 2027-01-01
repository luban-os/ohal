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
