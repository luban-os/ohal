// openhal.audio.native: the sound of a Linux system where nobody serves it, by the kernel's own devices.
export module openhal.audio.native;

import std;
export import openhal.audio.provider;

export namespace openhal::audio {

std::unique_ptr<Backend> by_devices();    // none where the kernel has no sound, and on every other system

}  // namespace openhal::audio
