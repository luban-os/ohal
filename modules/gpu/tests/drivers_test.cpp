// openhal.gpu.drivers: what is not loaded on which computer.
import std;
import mcpplibs.mtest;
import openhal.gpu.drivers;

using namespace mcpplibs::mtest;
using namespace openhal::gpu;

UTest Drivers__OnlyThoseOfTheCardsThatAreThere{"Drivers.OnlyThoseOfTheCardsThatAreThere", tag{"gpu"}, clause{"HAL-GPU-CONVERSATION"}, [] {
    const auto without = [](const Vendors& there, std::string_view manifest) {
        return std::ranges::contains(for_other_cards(there) | std::views::split(','), manifest, [](auto word) { return std::string_view(word); });
    };
    const Vendors nvidia{"0x10de"}, two{"0x8086", "0x10de"}, board{std::string(kBoard)};
    expect(without(nvidia, "radeon*") and without(nvidia, "intel_*") and without(nvidia, "asahi*") and without(nvidia, "lvp*"));
    expect(!without(nvidia, "nvidia*") and !without(nvidia, "nouveau*")) << "either may be the card's";
    expect(!without(two, "intel_*") and !without(two, "nvidia*") and without(two, "radeon*"));
    expect(!without(board, "freedreno*") and without(board, "nvidia*"));
    // Without a card whose drivers are known each is loaded: the one of a card nobody knows here, or one that draws by the processor.
    expect(eq(for_other_cards({}), std::string()) and eq(for_other_cards({"0x1414"}), std::string()));
}};
