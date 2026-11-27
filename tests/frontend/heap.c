extern void *malloc(unsigned long);
extern void free(void *);

struct Node { struct Node *next; };

int main(void) {
    struct Node *a = malloc(sizeof(struct Node));
    struct Node *b = malloc(sizeof(struct Node));
    a->next = b;
    struct Node *p = a->next;
    free(a);
    return p == b;
}
