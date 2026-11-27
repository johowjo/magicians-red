/* Closed-world byte routines for the pinned heatshrink benchmark.
 * They implement the C library operations used on byte buffers there. */
#include <stddef.h>

void *memcpy(void *destination, const void *source, size_t count) {
    unsigned char *dst = destination;
    const unsigned char *src = source;
    for (size_t i = 0; i < count; ++i)
        dst[i] = src[i];
    return destination;
}

void *memset(void *destination, int value, size_t count) {
    unsigned char *dst = destination;
    for (size_t i = 0; i < count; ++i)
        dst[i] = (unsigned char)value;
    return destination;
}

void *memmove(void *destination, const void *source, size_t count) {
    unsigned char *dst = destination;
    const unsigned char *src = source;
    if (dst < src) {
        for (size_t i = 0; i < count; ++i)
            dst[i] = src[i];
    } else {
        while (count > 0) {
            --count;
            dst[count] = src[count];
        }
    }
    return destination;
}
