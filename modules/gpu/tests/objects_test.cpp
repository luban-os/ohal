// openhal.gpu.objects: what a number names, as a program that gives its numbers again sees it.
#include <vulkan/vulkan_core.h>
import std;
import mcpplibs.mtest;
import openhal.gpu.objects;

using namespace mcpplibs::mtest;
using namespace openhal::gpu;

UTest Objects__APoolEndsItsOwnOnly{"Objects.APoolEndsItsOwnOnly", tag{"gpu"}, clause{"HAL-GPU-UNTRUSTED"}, [] {
    constexpr std::uint64_t kPool = 9, kOther = 8, kOne = 1, kTwo = 2;
    Objects    objects;
    const auto commands = [](std::uint64_t handle) { return Entry{.type = VK_OBJECT_TYPE_COMMAND_BUFFER, .handle = handle}; };
    objects.put(kOne, commands(11), kPool);
    objects.put(kTwo, commands(12), kPool);
    // One is freed by itself, and its number is another's: a program may take an object's address for its number.
    objects.remove(kOne);
    objects.put(kOne, {.type = VK_OBJECT_TYPE_DEVICE_MEMORY, .handle = 13});
    objects.reset(kPool);
    expect(eq(objects.handle(kOne, VK_OBJECT_TYPE_DEVICE_MEMORY), 13u) and !objects.find(kTwo));
    // The same from one pool to another, without its being freed before.
    objects.put(kTwo, commands(14), kPool);
    objects.put(kTwo, commands(15), kOther);
    objects.remove(kPool);
    expect(eq(objects.handle(kTwo, VK_OBJECT_TYPE_COMMAND_BUFFER), 15u));
    objects.remove(kOther);
    expect(!objects.find(kTwo) and objects.find(kOne));
}};
