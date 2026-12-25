// openhal.gpu.provider: the conversation of openhal §11 with the program that uses the cards.
export module openhal.gpu.provider;

import std;

export namespace openhal::gpu::provider {

// Serves the program at the other end of an openkal connection until it is gone. What the driver was given to do may not
// have ended then: whoever calls this ends the process.
int serve(std::uintptr_t connection);

// The program `openhal-gpu`: the connection is its input.
int program();

}  // namespace openhal::gpu::provider
