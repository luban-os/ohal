// openhal-codec: this system's video for one program, which starts it with one end of a message connection as its input.
import std;
import openhal.codec.system;

int main(int count, char** words) {
    const std::vector<std::string_view> given(words + 1, words + count);
    return openhal::codec::program(given);
}
