// SPDX-License-Identifier: GPL-3.0-or-later
/// @file ring_buffer.h
/// @brief Lock-free single-producer / single-consumer ring of timestamped audio blocks.
///
/// The producer is the libwaveform RX data callback, which runs on a high-priority (SCHED_FIFO) work queue and
/// must never block. The consumer is the slot assembler thread. Each block carries the UTC timestamp of its first
/// sample so the assembler can place samples at their exact position inside a UTC-aligned T/R slot, even if
/// packets are dropped.
#ifndef OCTOSKIM_RING_BUFFER_H
#define OCTOSKIM_RING_BUFFER_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/// Max mono 12 kHz samples per block. One VITA-49 packet decimated to 12 kHz is far smaller than this.
#define RB_BLOCK_SAMPLES 512

struct audio_block {
    int64_t t0_sec;     ///< UTC seconds of the first sample
    double t0_frac;     ///< Fraction of a second (0..1) of the first sample
    uint32_t n;         ///< Number of valid samples in s[]
    float s[RB_BLOCK_SAMPLES];
};

struct ring_buffer {
    struct audio_block *blocks;
    size_t capacity;              ///< Power of two
    size_t mask;
    _Atomic size_t head;          ///< Written by producer only
    _Atomic size_t tail;          ///< Written by consumer only
    _Atomic uint64_t dropped;     ///< Blocks dropped because the ring was full
};

/// @param capacity_blocks Rounded up to a power of two.
int rb_init(struct ring_buffer *rb, size_t capacity_blocks);
void rb_free(struct ring_buffer *rb);

/// Producer side. Returns a slot to fill, or NULL if the ring is full (the caller counts a drop and moves on).
struct audio_block *rb_producer_slot(struct ring_buffer *rb);
/// Producer side. Publishes the slot returned by rb_producer_slot.
void rb_producer_commit(struct ring_buffer *rb);

/// Consumer side. Returns the oldest unread block, or NULL if empty.
const struct audio_block *rb_consumer_peek(struct ring_buffer *rb);
/// Consumer side. Releases the block returned by rb_consumer_peek.
void rb_consumer_release(struct ring_buffer *rb);

size_t rb_used(struct ring_buffer *rb);

#endif // OCTOSKIM_RING_BUFFER_H
