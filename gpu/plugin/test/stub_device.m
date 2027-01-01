/* SPDX-License-Identifier: MIT */
/* In place of device.m: opens all parts, and answers nothing */
#include "g57m_objc.h"

@implementation AstroG57Device
- (id)initWithAcceleratorPort:(uint32_t)port {
    if (!(self = [super init])) return nil;
    g57.object = self;
    if (!g57k_open(port, G57_DRAW, &g57.kernel) && (g57.info = g57k_info(g57.kernel)) && g57m_memory_open(&g57, 0) && g57m_order_open(&g57) && g57m_encoding_open(&g57) &&
        g57m_pipelines_open(&g57, NULL)) return self;
    return [self release], nil; /* a test that sees this has lost anyway: what was open stays */
}
- (void)dealloc {
    if (g57.order) g57m_pipelines_close(&g57), g57m_encoding_close(&g57), g57m_order_close(&g57), g57m_memory_close(&g57);
    if (g57.kernel) g57k_close(g57.kernel);
    [super dealloc];
}
- (NSString *)name { return @"stub"; }
@end
