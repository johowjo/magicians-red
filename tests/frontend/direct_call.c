static int *identity(int *value) { return value; }

int main(void) {
  int x = 1;
  int *p = &x;
  int *q = identity(p);
  return q == &x ? 0 : 1;
}
