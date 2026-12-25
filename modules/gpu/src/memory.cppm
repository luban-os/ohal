// openhal.gpu.memory: the memory a program shares with the provider (openhal §11.4): files it made, each mapped once
// under the number it chose, for as long as a command or an object of the driver uses it.
export module openhal.gpu.memory;

import std;

export namespace openhal::gpu {

// One file, mapped. What the program writes there it may change at any time: nothing in it is looked at in place.
class Shared {
public:
    // What such a memory's length is a multiple of: this system's pages, and so what its drivers take.
    static std::uint64_t unit();
    // `file` is an openkal file, which is not kept.
    static std::expected<std::shared_ptr<Shared>, std::string> map(std::uintptr_t file, std::uint64_t bytes);
    // One made here, for memory a program may ask the file of later (`lend`).
    static std::expected<std::shared_ptr<Shared>, std::string> make(std::uint64_t bytes);
    ~Shared();
    Shared(const Shared&) = delete;
    Shared& operator=(const Shared&) = delete;

    std::span<std::byte> bytes() const { return bytes_; }
    // The file of one that was made here, which stays this one's; 0 where the program made it.
    std::uintptr_t file() const { return file_; }
    // A part of it; nothing where it is not all inside.
    std::optional<std::span<std::byte>> part(std::uint64_t offset, std::uint64_t size) const {
        if (offset > bytes_.size() || size > bytes_.size() - offset) return std::nullopt;
        return bytes_.subspan(static_cast<std::size_t>(offset), static_cast<std::size_t>(size));
    }

private:
    explicit Shared(std::span<std::byte> bytes) : bytes_(bytes) {}
    std::span<std::byte> bytes_;
    std::uintptr_t       file_ { 0 };
};

// Every shared memory by its number, for all threads.
class Memories {
public:
    // None: it was given, and could not be mapped.
    void put(std::uint32_t id, std::shared_ptr<Shared> memory) {
        const std::unique_lock lock(mutex_);
        all_[id] = std::move(memory);
    }
    // False when nothing was given for it.
    bool forget(std::uint32_t id) {
        std::shared_ptr<Shared> last;    // unmapped after the lock
        const std::unique_lock lock(mutex_);
        const auto at = all_.find(id);
        if (at == all_.end()) return false;
        last = std::move(at->second);
        all_.erase(at);
        return true;
    }
    bool holds(std::uint32_t id) const {
        const std::shared_lock lock(mutex_);
        return all_.contains(id);
    }
    std::shared_ptr<Shared> find(std::uint32_t id) const {
        const std::shared_lock lock(mutex_);
        const auto at = all_.find(id);
        return at == all_.end() ? nullptr : at->second;
    }

private:
    mutable std::shared_mutex                                  mutex_;
    std::unordered_map<std::uint32_t, std::shared_ptr<Shared>> all_;
};

}  // namespace openhal::gpu

module :private;

import openkal.fs;
import openkal.map;
import openkal.memory;
import openkal.types;

namespace openhal::gpu {

std::expected<std::shared_ptr<Shared>, std::string> Shared::map(std::uintptr_t handle, std::uint64_t bytes) {
    const kal_file file{handle};
    kal_node_info  info{};
    info.self_size = sizeof info;
    void* region = nullptr;
    if (bytes == 0 || kal_fs_file_info(file, kal::fs::field::size, &info) != kal_ok || info.size < bytes)
        return std::unexpected("the memory file is shorter than was said");
    if (kal_map_file(file, 0, bytes, (kal::map::write | kal::map::shared).bits, &region) != kal_ok)
        return std::unexpected("the memory file cannot be mapped");
    return std::shared_ptr<Shared>(new Shared({static_cast<std::byte*>(region), static_cast<std::size_t>(bytes)}));
}

std::uint64_t Shared::unit() { return std::max<std::uint64_t>(kal_memory_granularity(), 4096); }

std::expected<std::shared_ptr<Shared>, std::string> Shared::make(std::uint64_t bytes) {
    kal_file file{};
    const auto how = (kal::fs::open::anonymous | kal::fs::open::read | kal::fs::open::write).bits;
    if (kal_fs_open(kal_dir{}, nullptr, 0, how, &file) != kal_ok) return std::unexpected("no memory file can be made");
    auto mapped = kal_fs_truncate(file, bytes) == kal_ok ? map(file.h, bytes) : std::unexpected(std::string("the memory file cannot be so long"));
    if (mapped) (*mapped)->file_ = file.h;
    else kal::fs::close(file);
    return mapped;
}

Shared::~Shared() {
    kal_map_release(bytes_.data(), bytes_.size());
    if (file_) kal::fs::close(kal_file{file_});
}

}  // namespace openhal::gpu
