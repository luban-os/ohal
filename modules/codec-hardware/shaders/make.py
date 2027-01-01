#!/usr/bin/env python3
"""The shaders as words, in ../src/vulkan/shaders.cppm: make.py <glslc>"""
import pathlib, subprocess, sys, tempfile

here = pathlib.Path(__file__).resolve().parent
out = ["// openhal.codec.shaders: what the card runs to change pixels into planes and back. Made by shaders/make.py of shaders/*.comp: change those.",
       "export module openhal.codec.shaders;", "", "import std;", "", "export namespace openhal::codec::shaders {", ""]
for name in ("planes", "pixels"):
    with tempfile.TemporaryDirectory() as to:
        made = pathlib.Path(to) / "it"
        subprocess.run([sys.argv[1], "--target-env=vulkan1.3", "-O", "-o", made, here / f"{name}.comp"], check=True)
        data = made.read_bytes()
    words = [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data), 4)]
    out.append(f"inline constexpr std::array<std::uint32_t, {len(words)}> {name}{{")
    out += ["    " + " ".join(f"{w:#x}," for w in words[i:i + 16]) for i in range(0, len(words), 16)]
    out += ["};", ""]
out += ["}  // namespace openhal::codec::shaders", ""]
(here.parent / "src/vulkan/shaders.cppm").write_text("\n".join(out))
