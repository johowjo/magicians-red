#include <stddef.h>

int main(void) {
    int x = 0;
    int *p = &x;
    char bytes[8];
    ptrdiff_t n = (bytes + 7) - bytes;
    int *q = p;
    return n == 7 && q == &x ? 0 : 1;
}
