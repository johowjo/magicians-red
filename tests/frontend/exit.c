#include <stdlib.h>

int main(int argc, char **argv) {
    int x = 0;
    int *p = &x;
    if (argc > 1)
        exit(0);
    return p == &x ? 0 : 1;
}
