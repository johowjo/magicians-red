static const int table[2] = {1, 2};

int main(void) {
    const int *p = &table[1];
    return *p;
}
