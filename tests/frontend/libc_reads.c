#include <stdlib.h>
#include <string.h>
#include <strings.h>

int x;
int *p;

int main(void) {
    p = &x;
    srand(7);
    return rand() + strcmp("a", "b") + strncmp("c", "d", 1) +
           strcasecmp("E", "e") + strncasecmp("F", "f", 1) +
           (int)strlen("g") + *p;
}
