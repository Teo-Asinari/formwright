// Session logs: events written as JSON lines come back line for line, from
// the plain file while recording and from the compressed one after.
#include "dcc/session_record.hpp"

#include <cassert>
#include <filesystem>
#include <iostream>

int main() {
    using namespace dcc::rec;
    assert(quote("a\"b\\c\n") == "\"a\\\"b\\\\c\\n\"");
    assert(number(0.5) == "0.5" && number(1.0 / 3.0) == "0.333333");
    Json brush;
    brush.str("mode", "clay").num("radius", 0.25).boolean("invert", false);
    Json stroke;
    stroke.str("type", "stroke")
        .num("t0", 1.5)
        .object("brush", brush)
        .raw("samples", "[[0,10,20,1],[0.016,11,21,0.9]]");
    assert(stroke.text() ==
           "{\"type\":\"stroke\",\"t0\":1.5,\"brush\":{\"mode\":\"clay\","
           "\"radius\":0.25,"
           "\"invert\":false},\"samples\":[[0,10,20,1],[0.016,11,21,0.9]]}");
    const auto dir =
        std::filesystem::temp_directory_path() / "formwright_session_test";
    std::filesystem::remove_all(dir);
    std::filesystem::path closed;
    {
        SessionLog log(dir, "session-1");
        log.write(Json().str("type", "session").integer("schema", 1));
        log.write(stroke);
        // Readable while it is still being written.
        const auto live = read_session_lines(log.path());
        assert(live.size() == 2 && live[1] == stroke.text());
        closed = log.close();
    }
    assert(closed.extension() == ".zst" && std::filesystem::exists(closed));
    assert(!std::filesystem::exists(dir / "session-1.jsonl"));
    const auto lines = read_session_lines(closed);
    assert(lines.size() == 2 &&
           lines[0] == "{\"type\":\"session\",\"schema\":1}" &&
           lines[1] == stroke.text());
    // Read back: what the writer wrote, and missing keys as fallbacks.
    const auto v = parse(lines[1]);
    assert(v["type"].str() == "stroke" && v["t0"].num() == 1.5);
    assert(v["brush"]["mode"].str() == "clay" &&
           v["brush"]["radius"].num() == 0.25 &&
           !v["brush"]["invert"].yes(true));
    assert(v["samples"].size() == 2 && v["samples"][1][1].num() == 11 &&
           v["samples"][1][3].num() == 0.9);
    assert(v["missing"]["deeper"].num(7) == 7 && !v.has("missing"));
    assert(
        parse(" {\"s\":\"a\\\"b\\n\",\"n\":-2.5e1,\"z\":null} ")["s"].str() ==
        "a\"b\n");
    assert(parse("{\"n\":-2.5e1}")["n"].num() == -25.0);
    bool threw = false;
    try {
        (void)parse("{\"a\":");
    } catch (const std::runtime_error &) {
        threw = true;
    }
    assert(threw);
    std::filesystem::remove_all(dir);
    std::cout << "session record tests passed\n";
}
