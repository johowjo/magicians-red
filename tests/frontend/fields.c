struct Pair { int *left; int *right; };

int main(void) {
    int x, y;
    struct Pair pair;
    pair.left = &x;
    pair.right = &y;
    int *p = pair.left;
    int *q = pair.right;
    return p == q;
}
