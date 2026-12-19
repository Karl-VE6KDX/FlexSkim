// SPDX-License-Identifier: GPL-3.0-or-later
#include "ring_buffer.h"

#include <stdlib.h>
#include <string.h>

static size_t next_pow2(size_t v) {
    size_t p = 1;
    while (p < v) p <<= 1;
    return p;
}

int rb_init(struct ring_buffer *rb, size_t capacity_blocks) {
    memset(rb, 0, sizeof(*rb));
    rb->capacity = next_pow2(capacity_blocks < 2 ? 2 : capacity_blocks);
    rb->mask = rb->capacity - 1;
    rb->blocks = calloc(rb->capacity, sizeof(struct audio_block));
    if (!rb->blocks) return -1;
    atomic_init(&rb->head, 0);
    atomic_init(&rb->tail, 0);
    atomic_init(&rb->dropped, 0);
    return 0;
}

void rb_free(struct ring_buffer *rb) {
    free(rb->blocks);
    rb->blocks = NULL;
}

struct audio_block *rb_producer_slot(struct ring_buffer *rb) {
    const size_t head = atomic_load_explicit(&rb->head, memory_order_relaxed);
    const size_t tail = atomic_load_explicit(&rb->tail, memory_order_acquire);
    if (head - tail >= rb->capacity) {
        atomic_fetch_add_explicit(&rb->dropped, 1, memory_order_relaxed);
        return NULL;
    }
    return &rb->blocks[head & rb->mask];
}

void rb_producer_commit(struct ring_buffer *rb) {
    const size_t head = atomic_load_explicit(&rb->head, memory_order_relaxed);
    atomic_store_explicit(&rb->head, head + 1, memory_order_release);
}

const struct audio_block *rb_consumer_peek(struct ring_buffer *rb) {
    const size_t tail = atomic_load_explicit(&rb->tail, memory_order_relaxed);
    const size_t head = atomic_load_explicit(&rb->head, memory_order_acquire);
    if (tail == head) return NULL;
    return &rb->blocks[tail & rb->mask];
}

void rb_consumer_release(struct ring_buffer *rb) {
    const size_t tail = atomic_load_explicit(&rb->tail, memory_order_relaxed);
    atomic_store_explicit(&rb->tail, tail + 1, memory_order_release);
}

size_t rb_used(struct ring_buffer *rb) {
    return atomic_load_explicit(&rb->head, memory_order_acquire) -
           atomic_load_explicit(&rb->tail, memory_order_acquire);
}
