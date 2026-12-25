// openhal.disk.formats: the ways there are for a disk to lie in a file. A new one is a module beside these and a line here.
export module openhal.disk.formats;

import std;
export import openhal.disk.format;
export import openhal.disk.qcow2;
export import openhal.disk.raw;

export namespace openhal::disk {

inline std::array<const Format*, 2> formats() { return {&raw(), &qcow2()}; }

inline const Format* format_named(std::string_view name) {
    for (const auto* f : formats())
        if (f->name() == name) return f;
    return nullptr;
}

}  // namespace openhal::disk
