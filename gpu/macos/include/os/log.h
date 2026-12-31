#pragma once
#include <stdio.h>
#define os_log(log, ...) fputs("os_log at " __FILE__ "\n", stderr)
#define os_log_error(log, ...) fputs("os_log_error at " __FILE__ "\n", stderr)
