#include "internal.h"

#include <stdlib.h>
#include <string.h>

/*
 * Single-threaded O(1) Power-of-2 Buddy Allocator (4 KiB .. 64 MiB blocks).
 * Inspired by cmake-foundation / Flowkit buddy-arena architecture:
 * - Zero glibc malloc/calloc/realloc/free on Writer RG loops & Reader hot paths.
 * - O(1) tzcnt free-list lookup, O(1) split, O(1) XOR-buddy coalesce.
 * - Untouched pages inside 64 MiB slabs consume 0 RSS (demand-paged by OS).
 * - Freed blocks stay hot in L2/L3 cache for immediate reuse by next RG / query.
 */

#define FX_BUDDY_MIN_SHIFT  12u /* 4 KiB minimum block (order 0) */
#define FX_BUDDY_MAX_ORDER  14u /* 4 KiB << 14 = 64 MiB (order 14) */
#define FX_BUDDY_ORDERS     (FX_BUDDY_MAX_ORDER + 1u)
#define FX_BUDDY_MIN_BYTES  (1u << FX_BUDDY_MIN_SHIFT)
#define FX_BUDDY_SLAB_BYTES (1u << (FX_BUDDY_MIN_SHIFT + FX_BUDDY_MAX_ORDER))
#define FX_BUDDY_BLOCKS     (1u << FX_BUDDY_MAX_ORDER) /* 16384 x 4 KiB */
#define FX_BUDDY_MAX_SLABS  16u /* Up to 1 GiB virtual (0 RSS until touched) */
#define FX_BUDDY_FREE_FLAG  0x80u

typedef struct fx_buddy_node {
    struct fx_buddy_node *prev;
    struct fx_buddy_node *next;
} fx_buddy_node;

typedef struct {
    uint8_t *base;
    uint8_t *meta; /* FX_BUDDY_BLOCKS bytes: bit 7 = free, bits 0..3 = order */
} fx_buddy_slab;

static fx_buddy_slab g_slabs[FX_BUDDY_MAX_SLABS];
static uint32_t g_slab_count = 0u;
static fx_buddy_node *g_free[FX_BUDDY_ORDERS];
static uint32_t g_free_mask = 0u;

static inline uint32_t order_for_size(size_t size)
{
    if (size <= FX_BUDDY_MIN_BYTES) return 0u;
    size_t n = (size + FX_BUDDY_MIN_BYTES - 1u) >> FX_BUDDY_MIN_SHIFT;
    /* ceil(log2(n)) for n >= 2 */
    return 64u - (uint32_t)__builtin_clzll((unsigned long long)(n - 1u));
}

static inline void list_push(uint32_t order, void *ptr)
{
    fx_buddy_node *node = (fx_buddy_node *)ptr;
    fx_buddy_node *head = g_free[order];
    node->prev = NULL;
    node->next = head;
    if (head) head->prev = node;
    g_free[order] = node;
    g_free_mask |= (1u << order);
}

static inline void list_remove(uint32_t order, fx_buddy_node *node)
{
    if (node->prev) node->prev->next = node->next;
    else g_free[order] = node->next;
    if (node->next) node->next->prev = node->prev;
    if (!g_free[order]) g_free_mask &= ~(1u << order);
}

static inline void *list_pop(uint32_t order)
{
    fx_buddy_node *node = g_free[order];
    list_remove(order, node);
    return (void *)node;
}

static int find_slab(const void *ptr)
{
    uintptr_t p = (uintptr_t)ptr;
    for (uint32_t i = 0; i < g_slab_count; ++i) {
        uintptr_t base = (uintptr_t)g_slabs[i].base;
        if (p >= base && p - base < FX_BUDDY_SLAB_BYTES) return (int)i;
    }
    return -1;
}

static bool add_slab(void)
{
    if (g_slab_count >= FX_BUDDY_MAX_SLABS) return false;
    void *base = NULL;
    if (posix_memalign(&base, FX_BUDDY_MIN_BYTES, FX_BUDDY_SLAB_BYTES) != 0 || !base)
        return false;
    uint8_t *meta = calloc(FX_BUDDY_BLOCKS, 1u);
    if (!meta) {
        free(base);
        return false;
    }
    fx_buddy_slab *s = &g_slabs[g_slab_count++];
    s->base = (uint8_t *)base;
    s->meta = meta;
    s->meta[0] = (uint8_t)(FX_BUDDY_FREE_FLAG | FX_BUDDY_MAX_ORDER);
    list_push(FX_BUDDY_MAX_ORDER, base);
    return true;
}

void *fx_buddy_alloc(size_t size)
{
    if (!size) size = 1u;
    if (size > FX_BUDDY_SLAB_BYTES) return malloc(size);
    uint32_t order = order_for_size(size);
    uint32_t avail = g_free_mask >> order;
    if (!avail) {
        if (!add_slab()) return malloc(size);
        avail = g_free_mask >> order;
    }
    uint32_t k = order + (uint32_t)__builtin_ctz(avail);
    uint8_t *blk = (uint8_t *)list_pop(k);
    int si = find_slab(blk);
    fx_buddy_slab *s = &g_slabs[si];
    uint32_t idx = (uint32_t)((size_t)(blk - s->base) >> FX_BUDDY_MIN_SHIFT);
    while (k > order) {
        --k;
        uint32_t buddy_idx = idx + (1u << k);
        s->meta[buddy_idx] = (uint8_t)(FX_BUDDY_FREE_FLAG | k);
        list_push(k, s->base + ((size_t)buddy_idx << FX_BUDDY_MIN_SHIFT));
    }
    s->meta[idx] = (uint8_t)order;
    return blk;
}

void fx_buddy_free(void *ptr)
{
    if (!ptr) return;
    int si = find_slab(ptr);
    if (si < 0) {
        free(ptr);
        return;
    }
    fx_buddy_slab *s = &g_slabs[si];
    uint32_t idx = (uint32_t)((size_t)((uint8_t *)ptr - s->base) >> FX_BUDDY_MIN_SHIFT);
    uint32_t order = s->meta[idx] & 0x7fu;
    while (order < FX_BUDDY_MAX_ORDER) {
        uint32_t buddy_idx = idx ^ (1u << order);
        if (s->meta[buddy_idx] != (uint8_t)(FX_BUDDY_FREE_FLAG | order)) break;
        fx_buddy_node *buddy = (fx_buddy_node *)(void *)(s->base + ((size_t)buddy_idx << FX_BUDDY_MIN_SHIFT));
        list_remove(order, buddy);
        s->meta[buddy_idx] = 0u;
        idx &= ~(1u << order);
        ++order;
    }
    s->meta[idx] = (uint8_t)(FX_BUDDY_FREE_FLAG | order);
    list_push(order, s->base + ((size_t)idx << FX_BUDDY_MIN_SHIFT));
}

void *fx_buddy_realloc(void *ptr, size_t copy_bytes, size_t new_size)
{
    if (!ptr) return fx_buddy_alloc(new_size);
    if (!new_size) { fx_buddy_free(ptr); return NULL; }
    int si = find_slab(ptr);
    if (si >= 0) {
        fx_buddy_slab *s = &g_slabs[si];
        uint32_t idx = (uint32_t)((size_t)((uint8_t *)ptr - s->base) >> FX_BUDDY_MIN_SHIFT);
        uint32_t order = s->meta[idx] & 0x7fu;
        size_t cap = (size_t)FX_BUDDY_MIN_BYTES << order;
        if (new_size <= cap) return ptr; /* O(1) in-place no-op! */
    }
    void *np = fx_buddy_alloc(new_size);
    if (!np) return NULL;
    if (copy_bytes > new_size) copy_bytes = new_size;
    if (copy_bytes) memcpy(np, ptr, copy_bytes);
    fx_buddy_free(ptr);
    return np;
}
