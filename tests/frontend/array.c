int main(void) {
    int x, y;
    int *array[2];
    array[0] = &x;
    array[1] = &y;
    int *p = array[0];
    int *q = array[1];
    return p == q;
}
