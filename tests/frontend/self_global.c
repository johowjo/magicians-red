struct Node { struct Node *next; };
struct Node head = {&head};

int main(void) {
    struct Node *p = head.next;
    return p == &head;
}
