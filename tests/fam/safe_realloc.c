#include <stdlib.h>

struct item {
    int id;
};

struct my_list {
    long length;
    struct item list[] __attribute__((counted_by(length)));
};

/* Safe realloc-and-append idiom (flexible-array form): the whole struct
   (header + flexible array) is first grown by one element with realloc, then
   the new last element (index `length`, valid because the allocation now
   holds length+1 items) is written, and only afterwards is `length` bumped.
   The plugin must not flag this.
   Expected: 0 warnings. */
void add_item(struct my_list **lpp, int id)
{
    struct my_list *l = *lpp;
    void *tmp = realloc(l, sizeof(*l) + (l->length + 1) * sizeof(struct item));
    if (tmp == NULL) {
        return;
    }

    l = tmp;
    struct item *new_item = &l->list[l->length];
    new_item->id = id;
    l->length = l->length + 1;
    *lpp = l;
}
