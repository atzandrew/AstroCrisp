// SPDX-License-Identifier: MIT
/* i2c_mtk.hpp and aw9523.hpp on the computer, against a model of the controller, of the AW9523B and of a matrix without diodes.
 *   clang++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined input_test.cpp && ./a.out */
#include "aw9523.hpp"
#include "i2c_mtk.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>
using namespace astro;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

struct Expander {
    uint8_t reg[256]{}, keys[8]{}; /* keys: for each row, the columns that are down */
    bool latched = false;
    uint8_t rows() const {
        uint8_t columns = uint8_t(~reg[5] & 0x7f & ~reg[3]), low = 0; /* outputs that are low */
        for (int again = 0; again < 8; again++) /* low goes through every key that is down, in both directions */
            for (int r = 0; r < 8; r++)
                if (keys[r] & columns) low |= uint8_t(1 << r), columns |= keys[r];
        return uint8_t(~low);
    }
    void update() { if (uint8_t(~rows()) & uint8_t(~reg[6])) latched = true; }
    bool line_low() { update(); return latched; }
    void write(uint8_t at, uint8_t value) { reg[at] = value; update(); }
    uint8_t read(uint8_t at) {
        if (at == 0x10) return 0x23;
        if (at == 0) { const uint8_t v = rows(); latched = false; update(); return v; }
        return reg[at];
    }
} chip;

/* The controller: 8 bytes each way, and nothing happens without a start */
struct Controller {
    uint16_t reg[0x100]{};
    std::deque<uint8_t> out, in;
    bool dead = false, hangs = false;
    int resets = 0;
    uint16_t get(uint32_t at) { return reg[at]; }
    void set(uint32_t at, uint16_t v) {
        if (at == i2c::kStatus) { reg[at] &= uint16_t(~v); return; }
        if (at == i2c::kFifoClear) { out.clear(), in.clear(); return; }
        if (at == i2c::kReset && v) out.clear(), in.clear(), resets++, reg[i2c::kStatus] = 0;
        reg[at] = v;
        if (at != i2c::kStart || !v || hangs) return;
        CHECK(reg[i2c::kTiming] == 0x419 && reg[i2c::kLowTiming] == 0x123 && reg[i2c::kIo] == 3); /* set up */
        if (dead || reg[i2c::kAddress] != 0x5b << 1) { reg[i2c::kStatus] = 3; return; }
        CHECK(out.size() == reg[i2c::kLength] && out.size() <= 8);
        const uint8_t to = out[0];
        const bool reads = reg[i2c::kTransactions] == 2;
        CHECK(reg[i2c::kControl] == (reads ? 0x3a : 0x28));
        if (reads) for (int i = 0; i < reg[i2c::kLengthBack]; i++) in.push_back(chip.read(uint8_t(to + i)));
        else for (size_t i = 1; i < out.size(); i++) chip.write(uint8_t(to + i - 1), out[i]);
        out.clear();
        reg[i2c::kStatus] = 1;
    }
    void set_data(uint8_t v) { CHECK(out.size() < 8); out.push_back(v); }
    uint8_t get_data() { CHECK(!in.empty()); const uint8_t v = in.front(); in.pop_front(); return v; }
} controller;

static i2c::Result transfer(uint8_t device, const uint8_t *out, uint32_t n, uint8_t *in, uint32_t m) {
    return i2c::transfer(controller, device, out, n, in, m, [](auto done) { return done(); });
}
struct Access {
    bool read(uint8_t at, uint8_t &v) { return transfer(0x5b, &at, 1, &v, 1) == i2c::Result::good; }
    bool write(uint8_t at, uint8_t v) { const uint8_t o[] = {at, v}; return transfer(0x5b, o, 2, nullptr, 0) == i2c::Result::good; }
};
static void key(int row, int column, bool down) { if (down) chip.keys[row] |= uint8_t(1 << column); else chip.keys[row] &= uint8_t(~(1 << column)); }
static uint64_t bit(int row, int column) { return 1ull << (8 * column + row); }

int main() {
    using Look = Matrix::Look;
    i2c::set_up(controller);
    uint8_t v = 0, many[8];
    const uint8_t id = 0x10, long_one[9]{};
    CHECK(transfer(0x5b, &id, 1, &v, 1) == i2c::Result::good && v == 0x23 && !controller.reg[i2c::kMask] && !controller.reg[i2c::kStatus]);
    CHECK(transfer(0x5b, long_one, 9, nullptr, 0) == i2c::Result::bad_request && transfer(0x5b, &id, 1, many, 9) == i2c::Result::bad_request && transfer(0x5b, &id, 0, many, 1) == i2c::Result::bad_request);
    /* nobody there, and a bus that hangs: said, and good again afterwards */
    int resets = controller.resets;
    CHECK(transfer(0x5c, &id, 1, &v, 1) == i2c::Result::no_answer && controller.resets == resets + 1 && transfer(0x5b, &id, 1, &v, 1) == i2c::Result::good);
    controller.hangs = true; CHECK(transfer(0x5b, &id, 1, &v, 1) == i2c::Result::too_long); controller.hangs = false; CHECK(transfer(0x5b, &id, 1, &v, 1) == i2c::Result::good);

    Matrix m; bool quiet = false; Access a;
    CHECK(Matrix::set_up(a) && Matrix::watch(a, quiet) && quiet && !chip.line_low());
    /* every key alone: the line, the key, and quiet again */
    for (int r = 0; r < 8; r++) for (int c = 0; c < 7; c++) {
        key(r, c, true); CHECK(chip.line_low());
        CHECK(m.look(a) == Look::good && m.down == bit(r, c)); CHECK(Matrix::watch(a, quiet) && !quiet);
        key(r, c, false); CHECK(m.look(a) == Look::good && !m.down); CHECK(Matrix::watch(a, quiet) && quiet && !chip.line_low());
    }
    /* every two keys */
    for (int x = 0; x < 56; x++) for (int y = 0; y < x; y++) {
        key(x % 8, x / 8, true), key(y % 8, y / 8, true); CHECK(m.look(a) == Look::good && m.down == (bit(x % 8, x / 8) | bit(y % 8, y / 8)));
        key(x % 8, x / 8, false), key(y % 8, y / 8, false);
    }
    m.look(a); CHECK(!m.down);
    /* three corners of a rectangle: the state from before stays */
    key(0, 0, true), key(0, 1, true); m.look(a); const uint64_t two = m.down; key(1, 0, true); CHECK(m.look(a) == Look::unclear && m.down == two);
    key(1, 0, false); CHECK(m.look(a) == Look::good && m.down == two); key(0, 0, false), key(0, 1, false); m.look(a); CHECK(!m.down);
    /* Ctrl+Shift+Z, X, C, V are clear, with N and the full stop not */
    key(4, 6, true), key(3, 6, true); m.look(a); const uint64_t both = m.down; CHECK(both == (bit(4, 6) | bit(3, 6)));
    for (int c : {0, 1, 3, 4}) { key(3, c, true); CHECK(m.look(a) == Look::good && m.down == (both | bit(3, c))); key(3, c, false); m.look(a); CHECK(m.down == both); }
    key(3, 2, true); CHECK(m.look(a) == Look::unclear && m.down == both); key(3, 2, false); m.look(a);
    key(0, 3, true); CHECK(m.look(a) == Look::good && m.down == (both | bit(0, 3))); key(0, 3, false);
    key(4, 6, false), key(3, 6, false); m.look(a); CHECK(!m.down);
    /* Alt first, then Ctrl and Shift: still Alt and not C */
    key(4, 1, true); m.look(a); key(4, 6, true); m.look(a); key(3, 6, true); CHECK(m.look(a) == Look::good && m.down == (both | bit(4, 1)));
    CHECK(m.look(a) == Look::good && m.down == (both | bit(4, 1)));
    key(4, 1, false), key(4, 6, false), key(3, 6, false); m.look(a);
    /* a chip that does not answer */
    controller.dead = true; CHECK(m.look(a) == Look::no_answer && !Matrix::watch(a, quiet) && !Matrix::set_up(a) && !m.down);
    puts("ok: the controller, the chip and the matrix");
}
