#include "internal.h"

#include <string.h>

/* Roaring's portable no-run form. Each nonempty high-16 block is an array
 * of low-16 values or a bitmap, with the standard cardinality cutoff. */
enum { COOKIE = 12346, ARRAY_MAX = 4096, BITMAP_BYTES = FX_ROAR_SPAN / 8 };

static uint32_t get16(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static void put16(uint8_t *p, uint32_t n)
{
    p[0] = (uint8_t)n;
    p[1] = (uint8_t)(n >> 8);
}

static uint32_t block_bytes(uint32_t card)
{
    return card > ARRAY_MAX ? BITMAP_BYTES : card * 2;
}

size_t fx_roar_size(const uint32_t *cards, uint32_t blocks)
{
    size_t size = 8;
    for (uint32_t b = 0; b < blocks; ++b)
        if (cards[b]) size += 8 + block_bytes(cards[b]);
    return size;
}

void fx_roar_encode(uint8_t *out, const uint32_t *counts, uint32_t slots,
                    const uint32_t *cards, uint32_t blocks)
{
    uint32_t containers = 0;
    for (uint32_t b = 0; b < blocks; ++b) containers += cards[b] != 0;
    fx_put32(out, COOKIE);
    fx_put32(out + 4, containers);
    uint8_t *keycard = out + 8, *offset = keycard + containers * 4;
    uint8_t *payload = offset + containers * 4;
    for (uint32_t b = 0; b < blocks; ++b) {
        uint32_t card = cards[b];
        if (!card) continue;
        put16(keycard, b);
        put16(keycard + 2, card - 1);
        fx_put32(offset, (uint32_t)(payload - out));
        keycard += 4;
        offset += 4;
        uint32_t base = b * FX_ROAR_SPAN;
        uint32_t limit = slots - base < FX_ROAR_SPAN ? slots - base : FX_ROAR_SPAN;
        if (card > ARRAY_MAX) {
            memset(payload, 0, BITMAP_BYTES);
            for (uint32_t s = 0; s < limit; ++s)
                if (counts[base + s]) payload[s / 8] |= (uint8_t)(1u << (s % 8));
            payload += BITMAP_BYTES;
        } else {
            for (uint32_t s = 0; s < limit; ++s) {
                if (!counts[base + s]) continue;
                put16(payload, s);
                payload += 2;
            }
        }
    }
}

bool fx_roar_decode(const uint8_t *p, size_t size, uint32_t slots,
                    uint32_t occupied, uint8_t *bitmap)
{
    if (size < 8 || fx_u32(p) != COOKIE) return false;
    uint32_t containers = fx_u32(p + 4);
    if (containers > fx_ceil(slots, FX_ROAR_SPAN) || containers > (size - 8) / 8)
        return false;
    const uint8_t *keycard = p + 8, *offset = keycard + containers * 4;
    size_t at = 8 + containers * 8;
    uint32_t next_key = 0;
    for (uint32_t i = 0; i < containers; ++i, keycard += 4, offset += 4) {
        uint32_t key = get16(keycard), base = key * FX_ROAR_SPAN;
        uint32_t card = get16(keycard + 2) + 1, bytes = block_bytes(card);
        if (key < next_key || base >= slots || card > occupied ||
            fx_u32(offset) != at || bytes > size - at) return false;
        next_key = key + 1;
        uint32_t limit = slots - base < FX_ROAR_SPAN ? slots - base : FX_ROAR_SPAN;
        const uint8_t *data = p + at;
        uint8_t *bits = bitmap + base / 8;
        if (card > ARRAY_MAX) {
            if (fx_pop(data, 0, limit) != card ||
                (limit != FX_ROAR_SPAN && fx_pop(data, 0, FX_ROAR_SPAN) != card)) return false;
            memcpy(bits, data, limit / 8);
        } else {
            uint32_t next = 0;
            for (uint32_t j = 0; j < card; ++j) {
                uint32_t low = get16(data + j * 2);
                if (low < next || low >= limit) return false;
                next = low + 1;
                bits[low / 8] |= (uint8_t)(1u << (low % 8));
            }
        }
        occupied -= card;
        at += bytes;
    }
    return at == size && occupied == 0;
}
