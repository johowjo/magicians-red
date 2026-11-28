#include <string.h>

int main(void) {
    int x = 0;
    int *p = &x;
    char bytes[16];
    memset(bytes, 0, sizeof(bytes));
    __builtin_memset(bytes, 1, sizeof(bytes));
    memmove(bytes + 1, bytes, sizeof(bytes) - 1);
    int *q = p;
    return q == &x;
}
