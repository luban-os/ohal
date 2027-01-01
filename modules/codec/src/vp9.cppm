// openhal.codec.vp9: VP9 by a program, on every system and for whoever has no hardware. It is libvpx's, whose patents are given
// with it.
export module openhal.codec.vp9;

import std;
export import openhal.codec.provider;

export namespace openhal::codec {

std::unique_ptr<Backend> by_program();

}  // namespace openhal::codec
