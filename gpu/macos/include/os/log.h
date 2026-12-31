#pragma once
/* What clang makes of Apple's os_log macros: the text in a section of its own, the values in a buffer. `log show` finds the messages by the
 * program that loaded the plug-in and by the plug-in's name as the sender. */
#include <stddef.h>
#include <stdint.h>
struct os_log_s;
extern struct os_log_s _os_log_default;
extern void *__dso_handle;
void _os_log_impl(void *dso, struct os_log_s *log, uint8_t type, const char *format, uint8_t *values, uint32_t size);
#define OS_LOG_DEFAULT (&_os_log_default)
#define ASTRO_LOG(log, type, text, ...) \
    do { \
        static const char astro_text[] __attribute__((section("__TEXT,__oslogstring,cstring_literals"), aligned(1))) = text; \
        uint8_t astro_values[__builtin_os_log_format_buffer_size(text, ##__VA_ARGS__)] __attribute__((aligned(16))); \
        _os_log_impl(&__dso_handle, log, type, astro_text, __builtin_os_log_format(astro_values, text, ##__VA_ARGS__), sizeof(astro_values)); \
    } while (0)
#define os_log(log, ...) ASTRO_LOG(log, 0, __VA_ARGS__)
#define os_log_error(log, ...) ASTRO_LOG(log, 16, __VA_ARGS__)
