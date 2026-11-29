#include <stdlib.h>

struct Entry {
    int key;
    int *value;
};

int target;
int *copied;

int main(void) {
    struct Entry *source = malloc(2 * sizeof(*source));
    struct Entry *destination = malloc(2 * sizeof(*destination));
    source[1].value = &target;
    destination[0] = source[1];
    copied = destination[0].value;
    return copied == &target;
}
