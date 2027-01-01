/* SPDX-License-Identifier: MIT */
/* Each of the parts can fail to open: then there is no device, and what was open is closed again, in the other direction. Linked by device.sh, which puts itself
 * between the device and the parts (--wrap) */
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "fake.h"
#include "g57m_objc.h"
#include "program.h"
#include "spi/device.h"

static char said[64];
static int fails; /* which of them: 0 none */
static int references;
static void say(char c) { said[strlen(said)] = c; }
#define OPEN(result, bad, letter, n, name, args, pass) \
    result __real_##name args; \
    result __wrap_##name args { return say(letter), fails == n ? bad : __real_##name pass; }
#define CLOSE(letter, name, type) \
    void __real_##name(type x); \
    void __wrap_##name(type x) { say(letter), __real_##name(x); }
/* The kernel has room for 8 connections of a program, and a closed one counts until its thread has cleared it away: nothing that this test is about */
enum g57k_result __real_g57k_open(uint32_t port, uint32_t use, struct g57k **to);
enum g57k_result __wrap_g57k_open(uint32_t port, uint32_t use, struct g57k **to) {
    enum g57k_result r = G57K_REFUSED;
    say('K');
    for (int i = 0; fails != 1 && i < 1000 && (r = __real_g57k_open(port, use, to)) == G57K_NO_MEMORY; i++) usleep(2000);
    return r;
}
OPEN(bool, false, 'M', 2, g57m_memory_open, (struct g57m_device *d, uint64_t base), (d, base))
OPEN(bool, false, 'O', 3, g57m_order_open, (struct g57m_device *d), (d))
OPEN(bool, false, 'E', 4, g57m_encoding_open, (struct g57m_device *d), (d))
OPEN(bool, false, 'P', 5, g57m_pipelines_open, (struct g57m_device *d, const char *folder), (d, folder))
CLOSE('k', g57k_close, struct g57k *)
CLOSE('m', g57m_memory_close, struct g57m_device *)
CLOSE('o', g57m_order_close, struct g57m_device *)
CLOSE('e', g57m_encoding_close, struct g57m_device *)
CLOSE('p', g57m_pipelines_close, struct g57m_device *)
int __wrap_IOObjectRetain(uint32_t o) { return references++, 0; }
int __wrap_IOObjectRelease(uint32_t o) { return references--, 0; }

int main(void) {
    static const char *const order[] = {"KMOEPpeomk", "K", "KMk", "KMOmk", "KMOEomk", "KMOEPeomk"};
    for (int round = 0; round < 3; round++) {
        for (fails = 0; fails <= 5; fails++) {
            memset(said, 0, sizeof(said));
            void *const pool = objc_autoreleasePoolPush();
            AstroG57Device *const d = [[AstroG57Device alloc] initWithAcceleratorPort:1];
            CHECK((d != nil) == !fails, "step %d fails, and the device is %p", fails, (void *)d);
            [d release];
            objc_autoreleasePoolPop(pool);
            fake_idle();
            CHECK(!strcmp(said, order[fails]), "step %d: %s, not %s", fails, said, order[fails]);
            CHECK(references == 0, "step %d: %d references to the service", fails, references);
            CHECK(fake_living("AstroG57") == 0, "step %d: %u objects are left", fails, fake_living("AstroG57"));
        }
    }
    return check_end("device_open");
}
