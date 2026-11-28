#include <string.h>

int target;

int main(void) {
    int *source[1] = {&target};
    int *destination[1] = {0};
    int **returned = memcpy(destination, source, sizeof source);
    int *copied = destination[0];
    return copied != &target || returned != destination;
}
