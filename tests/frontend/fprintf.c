#include <stdio.h>

int main(void) {
    int x = 0;
    int *p = &x;
    fprintf(stderr, "%p", (void *)p);
    int *q = p;
    return q == &x ? 0 : 1;
}
