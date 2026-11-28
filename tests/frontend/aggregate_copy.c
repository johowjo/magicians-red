int first_target;
int second_target;
struct Pair { int *first; int *second; };
struct Pair source;
struct Pair destination;
int *copied;

int main(void) {
    source.first = &first_target;
    source.second = &second_target;
    destination = source;
    copied = destination.first;
    return copied != &first_target;
}
