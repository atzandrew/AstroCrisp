/* SPDX-License-Identifier: MIT */
/* Our own small stand-in for what the plug-in finds in macOS: Objective-C's basic classes (foundation.m), dispatch queues (dispatch.m), Metal's descriptors
 * (descriptors.m) and Metal's base classes for drivers (metal.m). For tests on Linux. Written from public documentation, from what PLAN.md's reports describe
 * and from what the real classes were seen to do (../bases_test.m, which runs on both). Where macOS forgives something, this doesn't: it says so and the
 * program fails at its end.
 *
 * This header is for the stand-in itself and for tests that look at it. What a program sees of Metal is in ../program.h. */
#pragma once
#include "metal_spi.h"

/* ---- what tests may ask ---- */

/* A rule was broken: counted, printed, and the program ends with an error */
void fake_wrong(const char *format, ...) __attribute__((format(printf, 1, 2)));
unsigned fake_wrongs(void);
void fake_on_purpose(bool y); /* what is wrong from now on is meant to be, and is not called FAIL */
void fake_expect_wrong(unsigned n); /* so many are on purpose: for tests of the stand-in */
/* Objects that live now, of classes whose name begins so. "" counts all */
unsigned fake_living(const char *prefix);
void fake_print_living(const char *prefix);
/* Waits until nothing is queued or running in any dispatch queue. Not from one of them */
void fake_idle(void);

/* ---- between its files ---- */

/* As in macOS: an id that answers retain and release, or a block */
void *fake_allocate(Class c);
unsigned fake_references(id o);
void *objc_autoreleasePoolPush(void);
void objc_autoreleasePoolPop(void *pool);
void *_Block_copy(const void *b);
void _Block_release(const void *b);

/* Of the Objective-C runtime, without its headers, whose BOOL is another one */
Class object_getClass(id o);
Class object_setClass(id o, Class c);
const char *class_getName(Class c);
const char *object_getClassName(id o);
Class class_getSuperclass(Class c);
size_t class_getInstanceSize(Class c);
_Bool class_respondsToSelector(Class c, SEL s);
_Bool class_conformsToProtocol(Class c, Protocol *p);
_Bool class_addMethod(Class c, SEL s, void (*imp)(void), const char *types);
/* More of Foundation than the plug-in needs */
@interface NSArray (Fake)
- (BOOL)containsObject:(id)x;
- (NSUInteger)indexOfObject:(id)x;
- (void)removeObjectAtIndex:(NSUInteger)i;
@end
void (*class_getMethodImplementation(Class c, SEL s))(void);
Class objc_getClass(const char *name);
const char *sel_getName(SEL s);
SEL sel_registerName(const char *name);
