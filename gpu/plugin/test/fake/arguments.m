/* SPDX-License-Identifier: MIT */
/* Metal's base classes for argument buffers: a layout, which knows the argument buffers behind pointers, and an encoder. What a driver has to write itself isn't here:
 * to call it ends the program. Which methods there are is as in macOS's class list; what they do is to be compared by ../bases_test.m. */
#include <stdlib.h>

#include "fake.h"

@interface NSObject (Arguments)
/* of a struct's type and what is in it */
- (NSArray *)members;
- (NSUInteger)argumentIndex;
- (NSUInteger)indirectArgumentIndex;
- (NSUInteger)dataType;
- (id)structType;
- (id)arrayType;
- (id)pointerType;
- (NSUInteger)arrayLength;
- (NSUInteger)argumentIndexStride;
- (NSUInteger)elementType;
- (id)elementStructType;
- (id)elementArrayType;
- (id)elementPointerType;
- (BOOL)elementIsArgumentBuffer;
/* the driver's */
- (id)newIndirectArgumentBufferLayoutWithStructType:(id)t;
- (id)newArgumentEncoderWithLayout:(id)l;
- (NSUInteger)encodedLength;
- (void)setArgumentBuffer:(id)b offset:(NSUInteger)o;
@end
/* Apple's class goes by the second, which for a struct in memory is the same number. Types that a test makes may have only the first */
static NSUInteger index_of(id m) { return [m respondsToSelector:@selector(indirectArgumentIndex)] ? [m indirectArgumentIndex] : [m argumentIndex]; }
enum { STRUCT = 1, ARRAY = 2, POINTER = 60 }; /* MTLDataType */

@interface _MTLIndirectArgumentBufferLayout : NSObject {
    id dev; /* not retained: the device outlives its layouts */
    struct behind { NSUInteger index; id layout; } *behind;
    unsigned count;
}
- (void)setStructType:(id)t withDevice:(id)d;
- (id)bufferLayoutForResourceAtIndex:(NSUInteger)i;
@end
@implementation _MTLIndirectArgumentBufferLayout
- (void)dealloc {
    for (unsigned i = 0; i < count; i++) [behind[i].layout release];
    free(behind), [super dealloc];
}
- (void)add:(id)type at:(NSUInteger)index {
    id l = [dev newIndirectArgumentBufferLayoutWithStructType:type];
    [l setStructType:type withDevice:dev];
    behind = realloc(behind, (count + 1) * sizeof(*behind)), behind[count++] = (struct behind){index, l};
}
- (void)pointer:(id)p at:(NSUInteger)index { if ([p elementIsArgumentBuffer]) [self add:[p elementStructType] at:index]; }
- (void)members:(id)type at:(NSUInteger)base {
    for (NSUInteger i = 0; i < [[type members] count]; i++) {
        id m = [[type members] objectAtIndex:i];
        const NSUInteger at = base + index_of(m);
        if ([m dataType] == STRUCT) [self members:[m structType] at:at];
        else if ([m dataType] == ARRAY) [self array:[m arrayType] at:at];
        else if ([m dataType] == POINTER) [self pointer:[m pointerType] at:at];
    }
}
- (void)array:(id)a at:(NSUInteger)base {
    for (NSUInteger i = 0; i < [a arrayLength]; i++) {
        const NSUInteger at = base + i * [a argumentIndexStride];
        if ([a elementType] == STRUCT) [self members:[a elementStructType] at:at];
        else if ([a elementType] == ARRAY) [self array:[a elementArrayType] at:at];
        else if ([a elementType] == POINTER) [self pointer:[a elementPointerType] at:at];
    }
}
- (void)setStructType:(id)t withDevice:(id)d { dev = d, [self members:t at:0]; }
- (id)bufferLayoutForResourceAtIndex:(NSUInteger)i {
    for (unsigned k = 0; k < count; k++) if (behind[k].index == i) return behind[k].layout;
    return nil;
}
- (id)device { return dev; }
- (NSUInteger)encodedLength { return ~0ul; }
- (NSUInteger)alignment { return ~0ul; }
- (NSUInteger)constantOffsetAtIndex:(NSUInteger)i { return ~0ul; }
- (BOOL)bufferLayoutMatchesFrontEndLayout { return YES; }
@end

@interface _MTLIndirectArgumentEncoder : _MTLObjectWithLabel {
    id layout, dev;
}
@end
@implementation _MTLIndirectArgumentEncoder
- (id)initWithLayout:(id)l device:(id)d { return (self = [super init]) ? layout = [l retain], dev = [d retain], self : nil; }
- (void)dealloc { [layout release], [dev release], [super dealloc]; }
- (id)layout { return layout; }
- (id)device { return dev; }
- (id)newArgumentEncoderForBufferAtIndex:(NSUInteger)i {
    id l = [layout bufferLayoutForResourceAtIndex:i];
    return l ? [dev newArgumentEncoderWithLayout:l] : nil;
}
- (void)setArgumentBuffer:(id)b startOffset:(NSUInteger)o arrayElement:(NSUInteger)e { [self setArgumentBuffer:b offset:o + e * [self encodedLength]]; }
@end
