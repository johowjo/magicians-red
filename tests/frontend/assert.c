#include <assert.h>

int main(void) {
    int x;
    int *p = &x;
    assert(p == &x);
    return 0;
}
