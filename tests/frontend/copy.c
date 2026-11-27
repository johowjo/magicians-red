int main(void) {
  int x = 1;
  int *p = &x;
  int *q = p;
  return q == &x ? 0 : 1;
}
