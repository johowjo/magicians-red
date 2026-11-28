#include <stddef.h>
#include <stdint.h>

int target;
struct Wrapper { int padding; int *link; };
int *copied;

static struct Wrapper *owner(int **link, size_t offset) {
    return (struct Wrapper *)((uintptr_t)link - offset);
}

int main(void) {
    struct Wrapper container;
    int **items[2];
    items[0] = &container.link;
    items[1] = 0;
    container.link = &target;
    struct Wrapper *base = owner(items[0], offsetof(struct Wrapper, link));
    copied = base->link;
    return copied != &target;
}
