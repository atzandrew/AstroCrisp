/* SPDX-License-Identifier: MIT */
/* The device opens and closes, with whatever parts are there, and nothing stays */
#include "check.h"
#include "fake.h"
#include "g57m_objc.h"
#include "program.h"

int main(void) {
    for (int i = 0; i < 20; i++) {
        void *const pool = objc_autoreleasePoolPush();
        AstroG57Device *const d = [[AstroG57Device alloc] initWithAcceleratorPort:0];
        CHECK(d != nil, "no device");
        if (!d) break;
        CHECK([[d name] length] > 0, "no name");
        id q = [d newCommandQueue], b = [q commandBuffer];
        CHECK(q && b, "queue %p, command buffer %p", (void *)q, (void *)b);
        [b commit], [b waitUntilCompleted];
        CHECK([b status] == 4, "%lu: %s", [b status], [[[b error] localizedDescription] UTF8String]);
        [q release];
        objc_autoreleasePoolPop(pool);
        fake_idle(), [d release], fake_idle();
    }
    CHECK(fake_living("AstroG57") == 0, "%u objects are left", fake_living("AstroG57"));
    fake_print_living("AstroG57");
    return check_end("open");
}
