/* SPDX-License-Identifier: MIT */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>

int panfrost_open_node(void) {
    for (int i = 128; i < 136; i++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/dri/renderD%d", i);
        const int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        drmVersion *v = drmGetVersion(fd);
        const int yes = v && !strcmp(v->name, "panfrost");
        drmFreeVersion(v);
        if (yes) return fd;
        close(fd);
    }
    return -1;
}
