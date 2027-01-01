// openhal.virtio.layout: virtio 1.2 over mmio, with split queues, as both of its sides have it in memory: numbers, and structures whose every
// member lies where the standard says. All of it is little-endian, as every processor this is for is. What the other side wrote is untrusted:
// nothing here looks at it, and whoever reads a structure copies it out first.
export module openhal.virtio.layout;

// The types of <cstdint>, which a kernel may not have, by what the compiler calls them.
namespace openhal::virtio::layout {
using u8  = __UINT8_TYPE__;
using u16 = __UINT16_TYPE__;
using u32 = __UINT32_TYPE__;
using u64 = __UINT64_TYPE__;
}  // namespace openhal::virtio::layout

export namespace openhal::virtio::layout {

// ── the registers (§4.2.2) ──────────────────────────────────────────

inline constexpr u32 kMagic = 0x7472'6976, kVersion = 2;    // "virt"; the version of these registers
namespace reg {
// Each is a word of 32 bits; a number of 64 bits has its upper half in the word after it.
inline constexpr u32 magic = 0x000, version = 0x004, device = 0x008, vendor = 0x00c, device_features = 0x010, device_features_half = 0x014,
                     driver_features = 0x020, driver_features_half = 0x024, queue = 0x030, queue_size_most = 0x034, queue_size = 0x038, queue_ready = 0x044,
                     notify = 0x050, interrupt_status = 0x060, interrupt_ack = 0x064, status = 0x070, queue_descriptors = 0x080, queue_available = 0x090,
                     queue_used = 0x0a0, region = 0x0ac, region_length = 0x0b0, region_address = 0x0b8, generation = 0x0fc, config = 0x100, bytes = 0x200;
}  // namespace reg
// Why a device interrupts.
namespace why { inline constexpr u32 used = 1, config = 2; }
// How far a driver has come, and that either side cannot go on (§2.1).
namespace status { inline constexpr u32 acknowledge = 1, driver = 2, driver_ok = 4, features_ok = 8, needs_reset = 64, failed = 128; }
// Of every device (§6).
namespace feature { inline constexpr u64 indirect = 1ull << 28, event_index = 1ull << 29, version_1 = 1ull << 32; }
namespace device { inline constexpr u32 network = 1, block = 2, console = 3, entropy = 4, gpu = 16, input = 18, sound = 25, files = 26; }

// ── queues (§2.7) ───────────────────────────────────────────────────

// A piece of memory for the device: what it reads, or writes where `writes` is set; the next of the chain where `more` is.
struct Descriptor {
    static constexpr u16 more = 1, writes = 2;
    u64 address;
    u32 length;
    u16 flags, next;
};
// The head of what the driver offers; an index of a descriptor follows for each place of the queue.
struct Available {
    static constexpr u16 quiet = 1;    // of `flags`: the driver looks by itself
    u16 flags, index;
};
// The head of what the device has done; an element follows for each place.
struct Used {
    static constexpr u16 quiet = 1;    // the device looks by itself
    u16 flags, index;
    struct Element { u32 head, written; };
};
inline constexpr u32 kQueueMost = 32768;    // and a power of two
// What the three parts of a queue of `size` take, and what their addresses are multiples of.
constexpr u64 descriptors_bytes(u32 size) { return u64{size} * sizeof(Descriptor); }
constexpr u64 available_bytes(u32 size) { return sizeof(Available) + u64{size} * 2; }
constexpr u64 used_bytes(u32 size) { return sizeof(Used) + u64{size} * sizeof(Used::Element); }
inline constexpr u32 kDescriptorsAlign = 16, kAvailableAlign = 2, kUsedAlign = 4;

// ── a disk (§5.2) ───────────────────────────────────────────────────

namespace block {
inline constexpr u32 kSector = 512;    // what every number of sectors counts, whatever `block_size` says
namespace feature {
inline constexpr u64 size_most = 1ull << 1, segments_most = 1ull << 2, geometry = 1ull << 4, read_only = 1ull << 5, block_size = 1ull << 6, flush = 1ull << 9,
                     topology = 1ull << 10, writeback = 1ull << 11, queues = 1ull << 12, discard = 1ull << 13, write_zeroes = 1ull << 14;
}
// A request is this, what is written or the ranges, room for what is read, and one byte for how it went.
struct Request {
    u32 type, reserved;
    u64 sector;
};
namespace type { inline constexpr u32 read = 0, write = 1, flush = 4, identity = 8, discard = 11, write_zeroes = 13; }
namespace went { inline constexpr u8 well = 0, error = 1, unsupported = 2; }
struct Range {
    static constexpr u32 unmap = 1;    // of `flags`, for zeroes: they may be let go
    u64 sector;
    u32 sectors, flags;
};
inline constexpr u32 kIdentity = 20;    // the bytes of a disk's name
struct Config {
    u64 sectors;
    u32 size_most, segments_most;
    u16 cylinders;
    u8  heads, track_sectors;
    u32 block_size;
    u8  physical_exponent, alignment;    // 2 to the first is the blocks of one that is written whole
    u16 least_blocks;
    u32 best_blocks;
    u8  writeback, reserved;
    u16 queues;
    u32 discard_sectors, discard_ranges, discard_alignment, zeroes_sectors, zeroes_ranges;
    u8  zeroes_unmap, padding[3];
};
}  // namespace block

// ── a network card (§5.1) ───────────────────────────────────────────

namespace net {
inline constexpr u32 kReceives = 0, kSends = 1;    // the queues
namespace feature { inline constexpr u64 checksum = 1ull << 0, guest_checksum = 1ull << 1, mtu = 1ull << 3, address = 1ull << 5, merged = 1ull << 15, status = 1ull << 16; }
struct Header {                                        // before each frame, both ways
    u8  flags, segments;
    u16 header_length, segment_length, checksum_from, checksum_at, buffers;
};
struct Config {
    static constexpr u16 up = 1;                       // of `status`: the link
    u8  address[6];
    u16 status, queue_pairs, mtu;
};
}  // namespace net

// ── a console, with named ports (§5.3) ──────────────────────────────

namespace console {
// The queues: of the first port, what is said of ports, and two for each port after the first.
inline constexpr u32 kReceives = 0, kSends = 1, kHears = 2, kTells = 3;
namespace feature { inline constexpr u64 size = 1ull << 0, ports = 1ull << 1; }
struct Config {
    u16 columns, rows;
    u32 ports, emergency;
};
struct Control {
    u32 port;
    u16 event, value;                                  // a port's name follows `named`
};
namespace event { inline constexpr u16 device_ready = 0, port_added = 1, port_removed = 2, port_ready = 3, is_console = 4, resized = 5, opened = 6, named = 7; }
}  // namespace console

// ── a graphics card: pictures and screens (§5.7) ────────────────────

namespace gpu {
inline constexpr u32 kControl = 0, kCursor = 1;        // the queues
namespace feature { inline constexpr u64 virgl = 1ull << 0, edid = 1ull << 1, uuid = 1ull << 2, blobs = 1ull << 3, context_kind = 1ull << 4; }
inline constexpr u32 kScreens = 16, kEdid = 1024;
struct Config { u32 happened, clears, screens, capability_sets; };
inline constexpr u32 kDisplayChanged = 1;              // of `happened`
namespace command {
inline constexpr u32 display_info = 0x100, create = 0x101, unref = 0x102, show = 0x103, flush = 0x104, transfer = 0x105, attach = 0x106, detach = 0x107,
                     capability_set_info = 0x108, capability_set = 0x109, edid = 0x10a, uuid = 0x10b, create_blob = 0x10c, show_blob = 0x10d, update_cursor = 0x300, move_cursor = 0x301;
}
namespace answer {
inline constexpr u32 done = 0x1100, display_info = 0x1101, capability_set_info = 0x1102, capability_set = 0x1103, edid = 0x1104, uuid = 0x1105, mapped = 0x1106,
                     unspecified = 0x1200, no_memory = 0x1201, no_screen = 0x1202, no_resource = 0x1203, no_context = 0x1204, wrong = 0x1205;
}
struct Header {                                        // of every command and of every answer
    static constexpr u32 fenced = 1, of_ring = 2;      // of `flags`
    u32 type, flags;
    u64 fence;
    u32 context;
    u8  ring, padding[3];
};
struct Rect { u32 x, y, width, height; };
// Four bytes of a pixel, by their order in memory.
namespace format { inline constexpr u32 bgra = 1, bgrx = 2, argb = 3, xrgb = 4, rgba = 67, xbgr = 68, abgr = 121, rgbx = 134; }
// What follows the header of a command, and of an answer.
struct Screen { Rect at; u32 enabled, flags; };        // `kScreens` of them answer `display_info`
struct Create { u32 resource, format, width, height; };
struct Named { u32 resource, padding; };               // `unref`, `detach`
struct Attach { u32 resource, runs; };                 // and so many `Run`
struct Run { u64 address; u32 length, padding; };
struct Transfer { Rect rect; u64 offset; u32 resource, padding; };
struct Show { Rect rect; u32 screen, resource; };      // resource 0: nothing
struct Flush { Rect rect; u32 resource, padding; };
struct AskEdid { u32 screen, padding; };
struct Edid { u32 size, padding; u8 edid[kEdid]; };
struct Cursor { u32 screen, x, y, padding, resource, hot_x, hot_y, reserved; };
}  // namespace gpu

// ── what is typed, pointed with and touched (§5.8) ──────────────────

namespace input {
inline constexpr u32 kEvents = 0, kStatus = 1;         // the queues
struct Event { u16 type, code; u32 value; };           // as Linux has them
// What a device is, asked by writing `select` and `which` and reading the rest.
namespace select { inline constexpr u8 none = 0, name = 0x01, serial = 0x02, ids = 0x03, properties = 0x10, events = 0x11, axis = 0x12; }
struct Config {
    u8 select, which, size, reserved[5];
    u8 data[128];
};
struct Ids { u16 bus, vendor, product, version; };
struct Axis { u32 least, most, fuzz, flat, resolution; };
}  // namespace input

// ── sound (§5.14) ───────────────────────────────────────────────────

namespace sound {
inline constexpr u32 kControl = 0, kEvents = 1, kPlays = 2, kRecords = 3;    // the queues
struct Config { u32 jacks, streams, channel_maps; };
namespace request {
inline constexpr u32 jack_info = 1, stream_info = 0x100, set_parameters = 0x101, prepare = 0x102, release = 0x103, start = 0x104, stop = 0x105, channel_map_info = 0x200;
}
namespace answer { inline constexpr u32 well = 0x8000, bad = 0x8001, unsupported = 0x8002, error = 0x8003; }
struct Query { u32 request, first, count, size; };
struct StreamInfo {
    u32 function_group, features;
    u64 formats, rates;                                // a bit for each of those below
    u8  direction, channels_least, channels_most, padding[5];
};
namespace direction { inline constexpr u8 output = 0, input = 1; }
namespace sample { inline constexpr u8 signed16 = 5, signed32 = 17, float32 = 19; }
namespace rate { inline constexpr u8 hz44100 = 6, hz48000 = 7, hz96000 = 10; }
struct OfStream { u32 request, stream; };
struct Parameters {
    u32 request, stream, buffer_bytes, period_bytes, features;
    u8  channels, sample, rate, padding;
};
struct Transfer { u32 stream; };                       // before the sound of a buffer
struct Went { u32 status, latency_bytes; };            // after it
}  // namespace sound

// ── a directory that is shared (§5.11) ──────────────────────────────

namespace files {
inline constexpr u32 kUrgent = 0, kRequests = 1;       // the queues: FUSE's requests, as Linux has them
struct Config { u8 tag[36]; u32 queues; };
}  // namespace files

}  // namespace openhal::virtio::layout

// Where the standard has each.
namespace openhal::virtio::layout {
static_assert(sizeof(Descriptor) == 16 && sizeof(Available) == 4 && sizeof(Used) == 4 && sizeof(Used::Element) == 8);
static_assert(sizeof(block::Request) == 16 && sizeof(block::Range) == 16 && sizeof(block::Config) == 64 && __builtin_offsetof(block::Config, discard_sectors) == 36 && __builtin_offsetof(block::Config, zeroes_unmap) == 56);
static_assert(sizeof(net::Header) == 12 && sizeof(net::Config) == 12 && sizeof(console::Config) == 12 && sizeof(console::Control) == 8);
static_assert(sizeof(gpu::Header) == 24 && sizeof(gpu::Screen) == 24 && sizeof(gpu::Run) == 16 && sizeof(gpu::Transfer) == 32 && sizeof(gpu::Show) == 24 && sizeof(gpu::Flush) == 24 && sizeof(gpu::Cursor) == 32 && sizeof(gpu::Edid) == 1032);
static_assert(sizeof(input::Event) == 8 && sizeof(input::Config) == 136 && sizeof(input::Ids) == 8 && sizeof(input::Axis) == 20);
static_assert(sizeof(sound::Query) == 16 && sizeof(sound::StreamInfo) == 32 && sizeof(sound::Parameters) == 24 && sizeof(sound::Went) == 8 && sizeof(files::Config) == 40);
}  // namespace openhal::virtio::layout
