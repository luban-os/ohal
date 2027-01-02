// A system that has the drivers of its own cards alone: each is loaded.
module openhal.gpu.loader;

namespace openhal::gpu {

void leave_out_drivers() {}
bool take_all_drivers() { return false; }

}  // namespace openhal::gpu
