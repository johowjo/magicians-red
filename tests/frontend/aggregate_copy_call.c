int first_target;
int second_target;
struct Pair { int *first; int *second; };
struct Pair source;
struct Pair destination;
int *copied;

static void copy_pair(struct Pair *to, const struct Pair *from) {
    *to = *from;
}

int main(void) {
    source.first = &first_target;
    source.second = &second_target;
    copy_pair(&destination, &source);
    copied = destination.first;
    return copied != &first_target;
}
