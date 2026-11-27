int main(void) {
  int x = 1;
  int y = 2;
  int *p = &x;
  int **r = &p;
  *r = &y;
  int *q = *r;
  return q == &y ? 0 : 1;
}
