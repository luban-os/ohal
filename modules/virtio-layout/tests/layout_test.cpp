// That a program which knows no more than the numbers finds a device's queue: as a driver lays it out, and as the standard says (virtio 1.2 §2.7).
import std;
import mcpplibs.mtest;
import openhal.virtio.layout;

using namespace mcpplibs::mtest;
using namespace openhal::virtio::layout;

UTest VirtioLayout__AQueueIsWhereTheStandardHasIt{"VirtioLayout.AQueueIsWhereTheStandardHasIt", tag{"virtio"}, clause{"HAL-VIRTIO-DEVICES"}, [] {
    expect(descriptors_bytes(256) == 4096u && available_bytes(256) == 516u && used_bytes(256) == 2052u);
    const Descriptor one{0x1122'3344'5566'7788, 0x0a0b'0c0d, Descriptor::more | Descriptor::writes, 7};
    const auto bytes = std::bit_cast<std::array<std::uint8_t, 16>>(one);
    expect(bytes == std::array<std::uint8_t, 16>{0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0x0d, 0x0c, 0x0b, 0x0a, 3, 0, 7, 0});
}};

UTest VirtioLayout__ADisksConfigurationIsSixtyFourBytes{"VirtioLayout.ADisksConfigurationIsSixtyFourBytes", tag{"virtio"}, clause{"HAL-VIRTIO-DEVICES"}, [] {
    block::Config is{};
    is.sectors = 1, is.block_size = 512, is.discard_sectors = 9, is.zeroes_unmap = 1;
    const auto bytes = std::bit_cast<std::array<std::uint8_t, 64>>(is);
    expect(bytes[0] == 1 && bytes[21] == 2 && bytes[36] == 9 && bytes[56] == 1);
}};
