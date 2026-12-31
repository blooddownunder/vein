// Both native clients use this queue. Stall acknowledgements while the user
// holds a modifier and drags, then release everything before the link recovers.
#include <assert.h>
#include <string.h>
#include "input_queue.h"

static bool key(InputQueue *q, uint16_t dev, uint16_t code, bool down, bool sync) {
    WireEvent e[] = {{dev, 1, code, 0, down}, {dev, 0, 0, 0, 0}};
    return input_push(q, e, sync ? 2 : 1);
}

static bool finish(InputQueue *q, uint16_t dev) {
    return input_push(q, &(WireEvent){.dev = dev}, 1);
}

static void drain(InputQueue *q) {
    WireInput p, copy;
    uint32_t first = q->head, last = q->tail;
    assert(input_acknowledge(q, last + 1) && input_acknowledge(q, first - 1));
    for (uint32_t next = first; next != last;) {
        input_packet(q, &p);
        assert(p.first == next && p.count > 0 && p.count <= INPUT_MAX && p.count <= last - next);
        input_packet(q, &copy);
        assert(!memcmp(&copy, &p, 8 + p.count * sizeof(WireEvent)));
        next += p.count;
        assert(input_acknowledge(q, next) == (next != last));
    }
    input_packet(q, &p);
    assert(p.first == last && !p.count && !q->down && !q->pending[0] && !q->pending[1]);
}

int main(void) {
    InputQueue q = {.head = UINT32_MAX - 7, .tail = UINT32_MAX - 7};
    WireEvent move[] = {{1, 3, 0, 0, 12}, {1, 3, 1, 0, 42}, {1, 0, 0, 0, 0}};
    assert(!key(&q, DEV_COUNT, 42, true, true));
    assert(!key(&q, DEV_KEYBOARD, INPUT_CODES, true, true));
    assert(!key(&q, DEV_KEYBOARD, 42, false, true));
    assert(key(&q, DEV_KEYBOARD, 42, true, true));
    assert(!key(&q, DEV_KEYBOARD, 42, true, true));
    assert(key(&q, DEV_TABLET, 0x110, true, true));
    while (input_push(&q, move, 3)) {}
    assert(!key(&q, DEV_KEYBOARD, 30, true, true));
    assert(!key(&q, DEV_KEYBOARD, 30, false, true));
    assert(key(&q, DEV_KEYBOARD, 42, false, true));
    assert(key(&q, DEV_TABLET, 0x110, false, true));
    assert(q.tail - q.head <= INPUT_CAPACITY && q.tail < q.head);
    drain(&q);

    // SDL also sends groups which remain open until the next SYN_REPORT.
    assert(!finish(&q, DEV_KEYBOARD));
    assert(key(&q, DEV_KEYBOARD, 29, true, false));
    assert(key(&q, DEV_TABLET, 0x111, true, false));
    while (input_push(&q, move, 2)) {}
    assert(finish(&q, DEV_TABLET));
    assert(finish(&q, DEV_KEYBOARD));
    assert(key(&q, DEV_TABLET, 0x111, false, false));
    assert(finish(&q, DEV_TABLET));
    assert(key(&q, DEV_KEYBOARD, 29, false, false));
    assert(finish(&q, DEV_KEYBOARD));
    assert(q.tail - q.head == INPUT_CAPACITY);
    drain(&q);

    // Receiving an ACK retires the press from the ring, not from held keys.
    assert(key(&q, DEV_KEYBOARD, 42, true, true));
    assert(!input_acknowledge(&q, q.tail));
    assert(q.down == 1 && key(&q, DEV_KEYBOARD, 42, false, true));
    drain(&q);
    return 0;
}
