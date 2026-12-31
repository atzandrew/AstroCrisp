// SPDX-License-Identifier: MIT
/* keys.hpp on the computer: a US keyboard, as macOS sees it, gives what is printed on the Astro's keys.
 *   clang++ -std=c++20 -Wall -Wextra -Werror -fsanitize=address,undefined keys_test.cpp && ./a.out */
#include "keys.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
using astro::Keys;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static const char layout[8][8] = {"1234567", "uwyteqr", "sd\tfgah", "zcnxvb\3", {',', 1, 'm', 2, ' ', '.', 4}, {'\\', 5, 6, 3, 7, 8, 'l'}, {'8', '9', 0x7f, 'p', 'o', '\r', '0'}, {'j', 'k', 'i'}};
static uint64_t bit(char c) {
    for (int r = 0; r < 8; r++) for (int k = 0; k < 7; k++) if (layout[r][k] == c) return 1ull << (8 * k + r);
    CHECK(!"no such key"); return 0;
}
/* What a US keyboard means with a report: a text such as "Command+c" */
static std::string means(const uint8_t *r) {
    static const char *const plain = "abcdefghijklmnopqrstuvwxyz1234567890\r\033\177\t -=[]\\\1;'`,./", *const shifted = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\r\033\177\t _+{}|\1:\"~<>?";
    std::string s;
    if (r[0] & 1) s += "Ctrl+";
    if (r[0] & 4) s += "Option+";
    if (r[0] & 8) s += "Command+";
    const uint8_t u = r[2];
    if (u >= 4 && u < 0x39) return s + (r[0] & 2 ? shifted : plain)[u - 4];
    return s + (r[0] & 2 ? "Shift+" : "") + "#" + std::to_string(u);
}
static uint16_t g_media;
static Keys::New g_new;
static bool look(Keys &k, uint64_t down, uint8_t *r) { g_new = k.look(down, r, g_media); return g_new.report; }
static void media(const char *held, char key, uint16_t what) {
    Keys k; uint8_t r[8]; uint64_t down = 0;
    for (; *held; held++) look(k, down |= bit(*held), r);
    CHECK(!g_media); CHECK(!look(k, down | bit(key), r) && g_new.media && g_media == what && !r[2]);
    CHECK(!look(k, down | bit(key), r) && !g_new.media && g_media == what); /* held */
    look(k, bit(key), r); CHECK(g_media == what && !r[2]); /* Fn goes up first */
    look(k, 0, r); CHECK(g_new.media && !g_media);
}
static void expect(const char *held, char key, const std::string &what) {
    Keys k; uint8_t r[8]; uint64_t down = 0;
    for (; *held; held++) look(k, down |= bit(*held), r);
    CHECK(look(k, down | bit(key), r));
    if (means(r) != what) { printf("FAIL: key %d gave '%s', not '%s'\n", key, means(r).c_str(), what.c_str()); exit(1); }
    look(k, 0, r); for (int i = 0; i < 8; i++) CHECK(!r[i]);
}
int main() {
    const char *from, *to;
    for (from = "1234567890qwertyuiopasdfghjklzxcvbnm,. \t\r\\\x7f"; *from; from++) expect("", *from, std::string(1, *from));
    from = "1234567890\\,.qwertyuiopasdfghjklzxcvbnm", to = "!@#$%^&*()|/?QWERTYUIOPASDFGHJKLZXCVBNM";
    for (int i = 0; from[i]; i++) expect("\3", from[i], std::string(1, to[i]));
    from = "12567890iopjkl\\m\t", to = "~`<>[]{}+-=_;\":'\033";
    for (int i = 0; from[i]; i++) expect("\2", from[i], std::string(1, to[i]));
    for (char c = 'a'; c <= 'z'; c++) expect("\4", c, std::string("Ctrl+") + c), expect("\1", c, std::string("Command+") + c), expect("\2\1", c, "Option+" + std::string(1, strchr("iopjklm", c) ? "+-=_;\"'"[strchr("iopjklm", c) - strchr("iopjklm", 'i')] : c));
    expect("\2", '3', "Option+3"), expect("\2", '4', "Option+@"), expect("\3", 0x7f, "#76"), expect("", 7, "#82"), expect("", 5, "#80"), expect("\2", 7, "#75"), expect("\3", 8, "Shift+#79");
    expect("\1\2", '\t', "Command+\033"); /* the window for programs that hang */
    Keys k; uint8_t r[8];
    from = "qwetcvbn"; { const uint16_t m[] = {Keys::kPlay, Keys::kPrevious, Keys::kNext, Keys::kMute, Keys::kQuieter, Keys::kLouder, Keys::kDarker, Keys::kBrighter};
    for (int i = 0; from[i]; i++) media("\2", from[i], m[i]); }
    media("\2\3", 'b', Keys::kLightLess), media("\2\3", 'n', Keys::kLightMore);
    for (int i = 0; i < 10; i++) expect("\2\3", "1234567890"[i], "#" + std::to_string(0x3a + i));
    /* two media keys, and a letter while one is held */
    look(k, bit(2), r), look(k, bit(2) | bit('c'), r), look(k, bit(2) | bit('c') | bit('v'), r); CHECK(g_media == (Keys::kQuieter | Keys::kLouder)); look(k, bit('v'), r); CHECK(g_media == Keys::kLouder);
    CHECK(look(k, bit('v') | bit('a'), r) && means(r) == "a" && g_media == Keys::kLouder); look(k, 0, r); CHECK(!g_media);
    /* Fn, Alt, and Fn let go: still Option, and the plain letter */
    look(k, bit(2), r), look(k, bit(2) | bit(1), r); CHECK(r[0] == 4); CHECK(!look(k, bit(1), r)); look(k, bit(1) | bit('o'), r); CHECK(means(r) == "Option+o"); look(k, 0, r);
    /* a key keeps what it was when Fn goes up first */
    look(k, bit(2), r), look(k, bit(2) | bit('k'), r); CHECK(means(r) == ";"); CHECK(!look(k, bit('k'), r)); look(k, 0, r);
    /* the next key before the last one is up, and nothing new without a change */
    look(k, bit('l'), r), look(k, bit('l') | bit('s'), r); CHECK(r[2] == 0x0f && r[3] == 0x16); look(k, bit('s'), r); CHECK(!r[2] && r[3] == 0x16); CHECK(!look(k, bit('s'), r)); look(k, 0, r);
    /* more keys than the report has room for */
    uint64_t all = 0; for (const char *c = "qwertyuio"; *c; c++) look(k, all |= bit(*c), r);
    for (int i = 2; i < 8; i++) CHECK(r[i]);
    CHECK(look(k, 0, r)); for (int i = 0; i < 8; i++) CHECK(!r[i]);
    puts("ok: macOS gets what is printed on the keys");
}
