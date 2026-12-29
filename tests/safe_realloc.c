#include <stdlib.h>

struct item {
    int id;
};

struct my_list {
    struct item *list __attribute__((counted_by(length)));
    long length;
};

/* Safe realloc-and-append idiom: the buffer is first grown to `length + 1`
   elements with realloc, then the new last element (index `length`, valid
   because the allocation now holds length+1 items) is written, and only
   afterwards is `length` bumped.  The plugin must not flag this.
   Expected: 0 warnings. */
void add_item(struct my_list *l, int id)
{
    void *tmp = realloc(l->list, (l->length + 1) * sizeof(struct item));
    if (tmp == NULL) {
        return;
    }

    l->list = tmp;
    struct item *new_item = &l->list[l->length];
    new_item->id = id;
    l->length = l->length + 1;
}