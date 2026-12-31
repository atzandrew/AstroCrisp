// SPDX-License-Identifier: MIT
/* clang++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined kext/touch_test.cpp && ./a.out */
#include "gt9897.hpp"
#include <cstdio>
#include <cstdlib>
#include <vector>
using namespace astro;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Chip {
    struct Touch { uint8_t id, type; uint16_t across, along; }; /* across: the panel's short side */
    uint8_t memory[8 + 82]{};
    bool answers = true;
    int seen_ = 0;
    void feel(std::vector<Touch> now) {
        auto sum = [](uint8_t *p, uint32_t n) { uint32_t s = 0; for (uint32_t i = 0; i < n; ++i) s += p[i]; p[n] = uint8_t(s), p[n + 1] = uint8_t(s >> 8); };
        memory[0] = 0x80, memory[2] = uint8_t(now.size());
        sum(memory, 6);
        uint8_t *p = memory + 8;
        for (auto &t : now) p[0] = uint8_t(t.id << 4 | t.type), p[2] = uint8_t(t.across), p[3] = uint8_t(t.across >> 8), p[4] = uint8_t(t.along), p[5] = uint8_t(t.along >> 8), p += 8;
        if (!now.empty()) sum(memory + 8, uint32_t(p - memory - 8));
    }
    bool read(uint32_t at, uint8_t *to, uint32_t n) { CHECK(at + n <= sizeof(memory)); for (uint32_t i = 0; i < n; ++i) to[i] = memory[at + i]; return answers; }
    bool seen() { ++seen_, memory[0] = 0; return answers; }
};
struct Said { bool button; uint32_t x, y; };

int main() {
    Chip chip; Fingers f{};
    CHECK(look(chip, f) == Look::nothing && !chip.seen_);
    /* two fingers, one goes, the other keeps its place; the report says so in the place of its number */
    chip.feel({{0, 0, 100, 200}, {3, 0, 1079, 2339}});
    CHECK(look(chip, f) == Look::fingers && f.down == 2 && f.at[0].x == 200 && f.at[0].y == 100 && f.at[3].x == 2339 && f.at[3].y == 1079 && chip.seen_ == 1);
    uint8_t r[kScreenBytes]; write(f, r);
    CHECK(r[0] == 7 && r[1] == 0 && u16(r + 2) == 200 && u16(r + 4) == 100 && r[18] == 7 && r[19] == 3 && u16(r + 20) == 2339 && r[6] == 0 && r[7] == 1 && r[60] == 10);
    CHECK(look(chip, f) == Look::nothing && f.down == 2);
    chip.feel({{3, 0, 500, 600}});
    CHECK(look(chip, f) == Look::fingers && f.down == 1); write(f, r);
    CHECK(r[0] == 4 && u16(r + 2) == 200 && r[18] == 7 && u16(r + 20) == 600); /* lifted where it was, still as a finger */
    chip.feel({}); CHECK(look(chip, f) == Look::fingers && !f.down); write(f, r); CHECK(r[18] == 4 && r[6] == 0);
    /* ten fingers, off the edge, a pen, wrong sums, too many, no answer */
    std::vector<Chip::Touch> ten; for (uint8_t i = 0; i < 10; ++i) ten.push_back({i, 0, uint16_t(i * 100), uint16_t(i * 200)});
    chip.feel(ten); CHECK(look(chip, f) == Look::fingers && f.down == 10 && f.at[9].x == 1800 && f.at[9].y == 900);
    chip.feel({{1, 0, 5000, 6000}}); CHECK(look(chip, f) == Look::fingers && f.at[1].x == 2339 && f.at[1].y == 1079);
    chip.feel({{1, 1, 5, 6}}); CHECK(look(chip, f) == Look::fingers && !f.down);
    const int seen = chip.seen_;
    chip.feel({{1, 0, 5, 6}}); chip.memory[10] ^= 1; CHECK(look(chip, f) == Look::unclear && chip.seen_ == seen && !f.down);
    chip.feel({{1, 0, 5, 6}}); chip.memory[6] ^= 1; CHECK(look(chip, f) == Look::unclear);
    chip.memory[2] = 15, chip.memory[6] = 0x8f, chip.memory[7] = 0; CHECK(look(chip, f) == Look::unclear);
    chip.answers = false; CHECK(look(chip, f) == Look::no_answer); chip.answers = true;
    /* the mouse: a tap stays still, a drag follows, a second finger does not count, also not when the first goes */
    Mouse m; std::vector<Said> said; auto say = [&](bool b, uint32_t x, uint32_t y) { said.push_back({b, x, y}); };
    auto step = [&](std::vector<Chip::Touch> t) { chip.feel(t); CHECK(look(chip, f) == Look::fingers); said.clear(); m.look(f, say); };
    step({}); CHECK(said.empty());
    step({{0, 0, 100, 200}}); CHECK(said.size() == 2 && !said[0].button && said[1].button && said[1].x == scale(200, kPanelHeight) && said[1].y == scale(100, kPanelWidth));
    step({{0, 0, 105, 205}}); CHECK(said.empty());
    step({{0, 0, 105, 205}, {1, 0, 900, 900}}); CHECK(said.empty());
    step({{0, 0, 100, 300}, {1, 0, 900, 900}}); CHECK(said.size() == 1 && said[0].button && said[0].x == scale(300, kPanelHeight));
    step({{1, 0, 900, 900}}); CHECK(said.size() == 1 && !said[0].button);
    step({{1, 0, 800, 800}}); CHECK(said.empty());
    step({}); CHECK(said.empty());
    step({{4, 0, 10, 20}}); CHECK(said.size() == 2);
    printf("ok: fingers, the report of a touch screen, and the mouse\n");
}
