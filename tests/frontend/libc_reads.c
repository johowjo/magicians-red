#include <stdlib.h>
#include <string.h>

int x;
int *p;

int main(void) {
    p = &x;
    srand(7);
    return rand() + strcmp("a", "b") + (int)strlen("c") + *p;
}
