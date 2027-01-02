// What a computer runs by, where no system is there to ask.
module openhal.power.system;

import std;
import openhal.power.stated;

namespace openhal::power {

std::unique_ptr<Backend> by_system() { return std::make_unique<Stated>(); }

}  // namespace openhal::power
