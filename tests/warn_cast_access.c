#include <stdint.h>
#include <assert.h>

struct item {
    uint32_t id : 7;
} __attribute__((packed));

static_assert(sizeof(struct item) == sizeof(uint8_t), "size must match");

struct item2 {
    uint32_t id : 9;
} __attribute__((packed));

static_assert(sizeof(struct item2) > sizeof(uint8_t),
              "item2 is bigger than u8");

struct my_list {
    uint8_t *list __attribute__((counted_by(len)));
    uint32_t len;
};

/* Casting the counted-by element access to a wider type: reading struct
   item (1 byte) from &list[0] under len >= 1 is in bounds, but reading
   struct item2 (2 bytes) reaches two elements, which the guard does not
   prove — only list_cast2 warns.

   Expected: 1 warning. */
uint32_t list_cast(struct my_list *l)
{
    if (l->len > 0) {
        struct item i = *(struct item *)&l->list[0]; /* no warning */
        return i.id;
    }
    return 0;
}

uint32_t list_cast2(struct my_list *l)
{
    if (l->len > 0) {
        struct item2 i = *(struct item2 *)&l->list[0]; /* warning */
        return i.id;
    }
    return 0;
}