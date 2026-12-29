/* Standalone CMake project demonstrating the counted_by_warning CMake
 * integration.  See the CMakeLists.txt in this directory for the build
 * commands, and the project README ("Integrating into other CMake
 * projects") for the general picture.
 *
 * Two functions below:
 *
 *   safe_read()  guarded by `len >= offset + sizeof(uint32_t)`; the
 *                four-byte read is provably within the buffer, so the
 *                plugin stays quiet.
 *
 *   bad_read()   guarded by `len >= offset + sizeof(uint8_t)`; the
 *                guard only guarantees one byte of room, but the read
 *                consumes four, so the plugin reports one diagnostic
 *                during the build:
 *
 *                  main.c:NN:CC: warning: counted-by-bounds: access may
 *                  be out of bounds: the guard only guarantees 1
 *                  element of room ... but this access reaches 4 ...
 *
 * The warning appears in the build output (visible with `cmake --build
 * build`).  The program itself still runs fine: main() sizes the backing
 * array larger than the logical length, so even the "out of bounds"
 * access stays within the physical allocation at run time.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct buffer {
    uint8_t *ptr __attribute__((counted_by(len)));
    uint32_t len;
};

/* Four bytes at [offset, offset+4), all guaranteed to be before the end
 * of the buffer by the guard.  No warning. */
static uint32_t safe_read(struct buffer *b, uint32_t offset)
{
    if (b->len >= offset + sizeof(uint32_t)) {
        uint32_t tmp;
        memcpy(&tmp, &b->ptr[offset], sizeof(uint32_t));
        return tmp;
    }
    return 0;
}

/* Same four-byte read, but the guard only guarantees one byte of room:
 * when offset == len - 1 the read spans [len-1, len+3).  The plugin
 * warns about this access. */
static uint32_t bad_read(struct buffer *b, uint32_t offset)
{
    if (b->len >= offset + sizeof(uint8_t)) {
        uint32_t tmp;
        memcpy(&tmp, &b->ptr[offset], sizeof(uint32_t));
        return tmp;
    }
    return 0;
}

int main(void)
{
    /* The backing array is deliberately larger than the logical length
     * (8 bytes of storage, len == 6), so the program is safe to run
     * even though bad_read() is logically out of bounds for large
     * offsets. */
    uint8_t storage[8] = {10, 20, 30, 40, 50, 60, 70, 80};
    struct buffer b = {.ptr = storage, .len = 6};

    printf("safe_read(&b, 2) -> %u\n", safe_read(&b, 2));
    printf("bad_read(&b, 4)  -> %u\n", bad_read(&b, 4));
    return 0;
}