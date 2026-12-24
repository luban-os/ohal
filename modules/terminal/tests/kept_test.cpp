// What a terminal keeps for who comes later (openhal 0.6 §10.6): no question to a terminal, and the modes
// that hold where what is kept begins, however the bytes were cut on their way.
import std;
import mcpplibs.mtest;
import openhal.terminal.pty.kept;

using namespace mcpplibs::mtest;
using openhal::terminal::pty::Kept;
using namespace std::string_literals;

namespace {

std::string given(std::string_view written, std::size_t least = 1u << 16) {
    Kept kept{least};
    kept.wrote(written);
    return kept.given();
}

// `text` without its control characters, for what a failure says.
std::string shown(std::string_view text) {
    std::string out;
    for (const unsigned char c : text) c < 0x20 || c >= 0x7f ? out += std::format("\\x{:02x}", c) : out += static_cast<char>(c);
    return out;
}

const std::vector<std::string> kQuestions{
    "\x1b[5n", "\x1b[6n", "\x1b[?6n", "\x1b[?996n",                             // DSR
    "\x1b[c", "\x1b[0c", "\x1b[>c", "\x1b[>0c", "\x1b[=c",                      // DA
    "\x1b" "Z", "\x05",                                                         // DECID, ENQ
    "\x1b[>q", "\x1b[>0q",                                                      // XTVERSION
    "\x1b[?u", "\x1b[?4m", "\x1b[?1;1;0S",                                      // kitty's flags, XTQMODKEYS, XTSMGRAPHICS
    "\x1b[?2026$p", "\x1b[4$p",                                                 // DECRQM
    "\x1b[11t", "\x1b[14t", "\x1b[14;2t", "\x1b[18t", "\x1b[19t", "\x1b[21t",   // reports
    "\x1bP$qm\x1b\\", "\x1bP+q544e\x1b\\", "\x1bP+Qname\x1b\\",                 // DECRQSS, XTGETTCAP, XTGETXRES
    "\x1b]4;1;?\x07", "\x1b]10;?\x07", "\x1b]11;?\x1b\\", "\x1b]12;?\x07",      // colours
    "\x1b]52;c;?\x07", "\x1b]21;foreground=?\x1b\\",                            // the clipboard, kitty's colours
    "\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\",                               // kitty's graphics
    "\x1b[6\rn",                                                                // a control carried out inside one
};

// What looks like a question and is none.
const std::vector<std::string> kSaid{
    "\x1b[31m", "\x1b[2 q", "\x1b[0 q", "\x1b[2J", "\x1b[5;10H", "\x1b[8;24;80t", "\x1b[22;0t", "\x1b[23;0t",
    "\x1b[?25l", "\x1b[>4;2m", "\x1b[>1u", "\x1b[<u", "\x1b[=5u", "\x1b[u", "\x1b[s", "\x1b[!p", "\x1b[m",
    "\x1b]0;what?\x07", "\x1b]2;?\x07", "\x1b]8;;http://a/?q=1\x1b\\", "\x1b]10;#ffffff\x07", "\x1b]52;c;aGk=\x07",
    "\x1bP1;2;3q#0;2;0;0;0\x1b\\", "\x1b_Ga=T,f=100;AAAA\x1b\\", "\x1b_Gi=1;a=q\x1b\\", "\x1b(B", "\x1b" "7",
};

}  // namespace

UTest Kept__HoldsNoQuestionToATerminal{"Kept.HoldsNoQuestionToATerminal", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    for (const auto& question : kQuestions) {
        const auto is = given("before" + question + "after");
        expect(is == "beforeafter") << shown(question) << " -> " << shown(is);
    }
    for (const auto& said : kSaid) {
        const auto is = given("before" + said + "after");
        expect(is == "before" + said + "after") << shown(said) << " -> " << shown(is);
    }
    // What is not yet whole is given as it stands: its end comes to who joins as it comes to all.
    expect(given("text\x1b[3") == "text\x1b[3");
    expect(given("text\x1b]0;tit") == "text\x1b]0;tit");
    // Given up: by CAN, by another sequence's beginning.
    expect(given("a\x1b[6\x18n") == "a\x1b[6\x18n");
    expect(given("a\x1b]0;x\x1b[6nb") == "a\x1b]0;xb");
}};

UTest Kept__TellsTheModesThatLeft{"Kept.TellsTheModesThatLeft", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    const std::string text(3000, 'x');
    // Set, changed and set again: what holds is said once, the alternate screen last with its own flags.
    const std::string modes = "\x1b[?1049h\x1b[?25l\x1b[?2004h\x1b[?1000;1006h\x1b[?1000l\x1b[?7h\x1b="
                              "\x1b[>1u\x1b[>4;2m\x1b[2;23r\x1b[1;4;38;5;200m\x1b[48:2::1:2:3m\x1b[24m\x1b[6 q"
                              "\x1b]0;first\x07\x1b[22;0t\x1b]2;second\x1b\\";
    const auto is = given(modes + text, 1000);
    const std::string said = "\x1b[?7h\x1b[?25l\x1b[?1000l\x1b[?1006h\x1b[?2004h\x1b="
                             "\x1b[>4;2m\x1b[2;23r\x1b[0;1;38;5;200;48:2::1:2:3m\x1b[6 q"
                             "\x1b]2;first\x07\x1b[22;2t\x1b]2;second\x07"
                             "\x1b[?1049h\x1b[>1u";
    expect(is.starts_with(said)) << shown(is.substr(0, 250));
    const auto rest = is.substr(std::min(said.size(), is.size()));
    expect(rest.size() >= 1000u && rest.size() <= 2000u) << rest.size();
    expect(rest == std::string(rest.size(), 'x'));

    // What was undone is not said, and a reset forgets.
    expect(given("\x1b[1m\x1b[?1049h\x1b[>5u\x1b[<u\x1b[?1049l\x1b[0m\x1b[r" + text, 1000).starts_with("x"));
    expect(given("\x1b[1m\x1b[?25l\x1b[>4;1m\x1b" "c" + text, 1000).starts_with("x"));
    expect(given("\x1b[1;31m\x1b[?25l\x1b[!p" + text, 1000).starts_with("x"));
    // While it is still kept it is not said twice.
    expect(given("\x1b[?25lshort", 1000) == "\x1b[?25lshort");
}};

UTest Kept__BeginsWhereACharacterOrASequenceDoes{"Kept.BeginsWhereACharacterOrASequenceDoes", tag{"terminal"},
                                                 clause{"HAL-TERMINAL"}, [] {
    for (const std::string_view unit : {"\x1b[38;2;10;20;30m", "\xe6\xbc\xa2", "\x1b]8;;http://example\x1b\\"}) {
        std::string written;
        while (written.size() < 8000) written += unit;
        for (std::size_t least = 1000; least < 1000 + unit.size(); ++least) {
            auto is = given(written, least);
            if (unit.starts_with("\x1b[38")) is.erase(0, is.find("m") + 1);    // what is said of the colour
            expect(is.size() >= least && is.size() <= 2 * least) << is.size();
            expect(is.starts_with(unit)) << least << " " << shown(is.substr(0, 40));
        }
    }
    // A sequence that never ends does not take what is kept with it: what is kept, and what has come of
    // the piece that is not yet passed on.
    const auto endless = given("\x1bP" + std::string(20000, 'y'), 5000);
    expect(endless.size() >= 5000u && endless.size() <= 10000u + 4096u) << endless.size();
}};

UTest Kept__IsTheSameHoweverItWasCut{"Kept.IsTheSameHoweverItWasCut", tag{"terminal"}, clause{"HAL-TERMINAL"}, [] {
    std::vector<std::string> parts = kQuestions;
    parts.append_range(kSaid);
    parts.append_range(std::vector<std::string>{
        "plain text\r\n", "more", "\xe6\xbc\xa2", "\x1b[?1049h", "\x1b[?1049l", "\x1b[?1h", "\x1b[1;32m", "\x1b[0m",
        "\x1b[3;9r", "\x1b]2;a title\x07", "\x1b", "[", "\x18", "\x1b]0;" + std::string(6000, 't') + "\x07",
        "\x1bP" + std::string(5000, 'd') + "\x1b\\"});
    std::mt19937 random(20261224);
    const auto below = [&](std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(random); };
    for (int round = 0; round < 200; ++round) {
        std::string written;
        while (written.size() < 20000) written += parts[below(parts.size())];
        written.resize(below(written.size()) + 1);    // cut off anywhere
        const std::size_t least = 100 + below(20000);
        const auto whole = given(written, least);
        Kept cut{least};
        const std::size_t longest = 1 + below(round % 2 ? 7 : 3000);
        for (std::size_t at = 0; at < written.size();) {
            const std::size_t n = std::min(1 + below(longest), written.size() - at);
            cut.wrote(std::string_view(written).substr(at, n));
            at += n;
        }
        expect(fatal(cut.given() == whole)) << "round " << round << ": " << cut.given().size() << " and " << whole.size();
    }
}};
