/* What macOS says about surfaces with Apple's lossless compression, and what a texture on one does:
 *   surface_probe          the answer of CoreVideo, the surface's layout, a cleared texture
 *   surface_probe calls    also the exported functions that CoreVideo calls for its answer */
#include <stdint.h>
#include <stddef.h>
typedef struct objc_object *id;
typedef struct objc_selector *SEL;
typedef unsigned long NSUInteger;
typedef signed char BOOL;
int printf(const char *, ...);
int strcmp(const char *, const char *);
void *dlsym(void *, const char *);
typedef struct { const char *file; void *base; const char *name; void *at; } Dl_info;
int dladdr(const void *, Dl_info *);
id objc_getClass(const char *);
id MTLCreateSystemDefaultDevice(void);
uint32_t CGMainDisplayID(void);
typedef struct { double red, green, blue, alpha; } MTLClearColor;
typedef struct { NSUInteger x, y, z, w, h, d; } MTLRegion;
@interface NSObject
+ (id)new;
- (id)description;
- (const char *)UTF8String;
+ (id)texture2DDescriptorWithPixelFormat:(NSUInteger)f width:(NSUInteger)w height:(NSUInteger)h mipmapped:(BOOL)m;
- (void)setUsage:(NSUInteger)u;
- (id)newTextureWithDescriptor:(id)d iosurface:(void *)s plane:(NSUInteger)p;
- (id)newCommandQueue;
- (id)commandBuffer;
+ (id)renderPassDescriptor;
- (id)colorAttachments;
- (id)objectAtIndexedSubscript:(NSUInteger)i;
- (void)setTexture:(id)t;
- (void)setLoadAction:(NSUInteger)a;
- (void)setStoreAction:(NSUInteger)a;
- (void)setClearColor:(MTLClearColor)c;
- (id)renderCommandEncoderWithDescriptor:(id)d;
- (void)endEncoding;
- (void)commit;
- (void)waitUntilCompleted;
- (id)error;
- (void)getBytes:(void *)b bytesPerRow:(NSUInteger)r fromRegion:(MTLRegion)g mipmapLevel:(NSUInteger)l;
@end
#define ALL ((void *)-2L) /* RTLD_DEFAULT */
static uint64_t ask(const char *name, void *s) { /* a function of IOSurface about plane 0; -1: there is none with this name */
    uint64_t (*f)(void *, size_t) = (uint64_t(*)(void *, size_t))dlsym(ALL, name);
    return f ? f(s, 0) : ~0ull;
}
static const uint32_t LOSSLESS = 0x26424741, PLAIN = 0x42475241;
extern uint8_t CVIsCompressedPixelFormatAvailable(uint32_t);
extern int CVPixelBufferCreate(const void *, size_t, size_t, uint32_t, const void *, void **);
extern void *CVPixelBufferGetIOSurface(void *);
extern const void *kCVPixelBufferIOSurfacePropertiesKey;
extern const char kCFTypeDictionaryKeyCallBacks[], kCFTypeDictionaryValueCallBacks[];
extern const void *CFDictionaryCreate(const void *, const void **, const void **, long, const void *, const void *);

static uint64_t plain(uint64_t p) { return p & 0x7fffffffffull; }
static uint64_t target(uint64_t at) { /* where a BL or B goes, through a stub if there is one */
    const uint32_t i = *(const uint32_t *)at;
    uint64_t to = at + (((int64_t)(int32_t)(i << 6)) >> 4);
    const uint32_t *s = (const uint32_t *)to;
    if ((s[0] & 0x9f000000) == 0x90000000) {
        uint64_t page = (to & ~4095ull) + ((((int64_t)(int32_t)(s[0] << 8) >> 13 << 2) | (s[0] >> 29 & 3)) << 12);
        if ((s[1] & 0xffc00000) == 0xf9400000) return plain(*(const uint64_t *)(page + (s[1] >> 10 & 4095) * 8));
        if ((s[1] & 0xffc00000) == 0x91000000 && (s[2] & 0xffc00000) == 0xf9400000) return plain(*(const uint64_t *)(page + (s[1] >> 10 & 4095) + (s[2] >> 10 & 4095) * 8));
        if ((s[1] & 0xffc00000) == 0x91000000) return page + (s[1] >> 10 & 4095);
    }
    return to;
}
static void calls(uint64_t from, int depth) {
    static uint64_t seen[64];
    static int n;
    for (int k = 0; k < n; k++) if (seen[k] == from) return;
    if (n == 64) return;
    seen[n++] = from;
    printf("%*scode %llx:", 2 * depth, "", from);
    for (int k = 0; k < 160; k++) printf(" %08x", ((const uint32_t *)from)[k]);
    printf("\n");
    for (uint64_t at = from; at < from + 640; at += 4) {
        const uint32_t i = *(const uint32_t *)at;
        if (at > from && (i == 0xd65f0fff || i == 0xd65f03c0)) break;
        if ((i & 0x7c000000) != 0x14000000 || (!(i >> 31) && ((i & 0x03ffffff) < 160 || (i & 0x03ffffff) > 0x03ffff60))) continue;
        const uint64_t to = target(at);
        Dl_info d = {0};
        const int known = dladdr((const void *)to, &d);
        printf("%*s%llx -> %llx %s %s+%llx\n", 2 * depth + 2, "", at, to, known && d.file ? d.file : "?", known && d.name ? d.name : "?", known ? to - (uint64_t)d.at : 0);
        Dl_info own = {0};
        dladdr((const void *)from, &own);
        if (depth < 3 && known && d.base == own.base) calls(to, depth + 1);
    }
}

static void surface(id device, uint32_t format, size_t w, size_t h) {
    const void *none = CFDictionaryCreate(0, 0, 0, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
    const void *attributes = CFDictionaryCreate(0, &kCVPixelBufferIOSurfacePropertiesKey, &none, 1, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
    void *pixels = 0;
    const int made = CVPixelBufferCreate(0, w, h, format, attributes, &pixels);
    void *s = pixels ? CVPixelBufferGetIOSurface(pixels) : 0;
    printf("%c%c%c%c %zux%zu: created %d, surface %s\n", format >> 24, format >> 16 & 255, format >> 8 & 255, format & 255, w, h, made, s ? "yes" : "no");
    if (!s) return;
    static const char *const whole[] = {"IOSurfaceGetPlaneCount", "IOSurfaceGetWidth", "IOSurfaceGetHeight", "IOSurfaceGetBytesPerRow", "IOSurfaceGetBytesPerElement", "IOSurfaceGetElementWidth", "IOSurfaceGetElementHeight", "IOSurfaceGetAllocSize"},
        *const planes[] = {"IOSurfaceGetWidthOfPlane", "IOSurfaceGetHeightOfPlane", "IOSurfaceGetBytesPerRowOfPlane", "IOSurfaceGetBytesPerElementOfPlane", "IOSurfaceGetElementWidthOfPlane", "IOSurfaceGetCompressionTypeOfPlane", "IOSurfaceGetCompressionFootprintOfPlane", "IOSurfaceGetWidthInCompressedTilesOfPlane", "IOSurfaceGetHeightInCompressedTilesOfPlane",
                           "IOSurfaceGetBytesPerTileDataOfPlane", "IOSurfaceGetBytesPerRowOfTileDataOfPlane", "IOSurfaceGetBytesPerCompressedTileHeaderOfPlane", "IOSurfaceGetBytesPerRowOfCompressedTileHeadersOfPlane"};
    for (int i = 0; i < 8; i++) printf("  %s %lld\n", whole[i], (long long)ask(whole[i], s));
    for (int i = 0; i < 13; i++) printf("  %s %lld\n", planes[i], (long long)ask(planes[i], s));
    printf("  plane 0 starts at %lld\n", (long long)(ask("IOSurfaceGetBaseAddressOfPlane", s) - ask("IOSurfaceGetBaseAddress", s)));
    id d = [(id)objc_getClass("MTLTextureDescriptor") texture2DDescriptorWithPixelFormat:80 width:w height:h mipmapped:0];
    [d setUsage:5];
    id t = [device newTextureWithDescriptor:d iosurface:s plane:0];
    printf("  texture: %s\n", t ? "yes" : "no");
    if (!t) return; /* right for a compressed one: only Apple's GPUs have that layout */
    id pass = [(id)objc_getClass("MTLRenderPassDescriptor") renderPassDescriptor], a = [[pass colorAttachments] objectAtIndexedSubscript:0], buffer = [[device newCommandQueue] commandBuffer];
    [a setTexture:t], [a setLoadAction:2], [a setStoreAction:1], [a setClearColor:(MTLClearColor){1, .5, 0, 1}];
    [[buffer renderCommandEncoderWithDescriptor:pass] endEncoding];
    [buffer commit], [buffer waitUntilCompleted];
    uint32_t got[4] = {0};
    [t getBytes:got bytesPerRow:16 fromRegion:(MTLRegion){w - 4, h - 1, 0, 4, 1, 1} mipmapLevel:0];
    printf("  cleared: error %s, last pixel %08x (ffff8000)\n", [buffer error] ? [[[buffer error] description] UTF8String] : "none", got[3]);
}

int main(int argc, char **argv) {
    CGMainDisplayID();
    id device = MTLCreateSystemDefaultDevice();
    static const uint32_t formats[] = {0x26424741, 0x26526841, 0x26387630, 0x26387666, 0x2d387630, 0x26773430}; /* &BGA &RhA &8v0 &8vf -8v0 &w40 */
    for (int i = 0; i < 6; i++) printf("CoreVideo has %c%c%c%c: %d\n", formats[i] >> 24, formats[i] >> 16 & 255, formats[i] >> 8 & 255, formats[i] & 255, CVIsCompressedPixelFormatAvailable(formats[i]));
    surface(device, PLAIN, 1024, 916);
    surface(device, LOSSLESS, 1024, 916);
    if (argc > 1) calls(plain((uint64_t)dlsym(ALL, "CVIsCompressedPixelFormatAvailable")), 0);
    return 0;
}
