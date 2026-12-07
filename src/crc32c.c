#include "internal.h"

#include <stdatomic.h>

#if FX_X86_AVX2
#include <cpuid.h>
static bool cpu_avx2(void)
{
    unsigned a, b, c, d;
    const unsigned xsave = bit_AVX | bit_OSXSAVE;
    if (!__get_cpuid(1, &a, &b, &c, &d) || (c & xsave) != xsave ||
        !__get_cpuid_count(7, 0, &a, &b, &c, &d) || !(b & bit_AVX2)) return false;
    /* Both the XMM and YMM state must be enabled by the operating system. */
    __asm__ volatile("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
    return (a & 6) == 6;
}

bool fx_avx2(void)
{
    static atomic_uint mode;
    unsigned selected = atomic_load_explicit(&mode, memory_order_relaxed);
    if (!selected) {
        selected = cpu_avx2() ? 2u : 1u;
        atomic_store_explicit(&mode, selected, memory_order_relaxed);
    }
    return selected == 2;
}
#endif

#if !defined(FIDX_SCALAR_CRC) && !defined(__FILC__) && (defined(__GNUC__) || defined(__clang__))
#if defined(__x86_64__)
#include <nmmintrin.h>
#if defined(__clang__) && __clang_major__ >= 16
#define FX_CRC_TARGET __attribute__((target("sse4.2,crc32")))
#else
#define FX_CRC_TARGET __attribute__((target("sse4.2")))
#endif
#define FX_CRC_WORD(c, n) ((uint32_t)_mm_crc32_u64((c), (n)))
#define FX_CRC_DWORD(c, n) _mm_crc32_u32((c), (n))
#define FX_CRC_HALF(c, n) _mm_crc32_u16((c), (n))
#define FX_CRC_BYTE(c, n) _mm_crc32_u8((c), (n))
static bool hardware_available(void)
{
    unsigned a, b, c, d;
    return __get_cpuid(1, &a, &b, &c, &d) && (c & bit_SSE4_2);
}
#elif defined(__aarch64__) && (defined(__linux__) || defined(__ARM_FEATURE_CRC32))
#include <arm_acle.h>
#if defined(__linux__)
#include <sys/auxv.h>
#endif
#define FX_CRC_TARGET __attribute__((target("+crc")))
#define FX_CRC_WORD(c, n) __crc32cd((c), (n))
#define FX_CRC_DWORD(c, n) __crc32cw((c), (n))
#define FX_CRC_HALF(c, n) __crc32ch((c), (n))
#define FX_CRC_BYTE(c, n) __crc32cb((c), (n))
static bool hardware_available(void)
{
#if defined(__ARM_FEATURE_CRC32)
    return true;
#else
    return (getauxval(AT_HWCAP) & (1UL << 7)) != 0; /* Linux arm64 HWCAP_CRC32 */
#endif
}
#endif
#endif

uint32_t fx_crc32c_scalar(uint32_t crc, const uint8_t *p, size_t n)
{
    static const uint32_t table[16] = {
        0x00000000u, 0x105ec76fu, 0x20bd8edeu, 0x30e349b1u,
        0x417b1dbcu, 0x5125dad3u, 0x61c69362u, 0x7198540du,
        0x82f63b78u, 0x92a8fc17u, 0xa24bb5a6u, 0xb21572c9u,
        0xc38d26c4u, 0xd3d3e1abu, 0xe330a81au, 0xf36e6f75u
    };
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ table[crc & 15];
        crc = (crc >> 4) ^ table[crc & 15];
    }
    return ~crc;
}

#if defined(FX_CRC_TARGET)
enum { FX_CRC_LANE = 1024 };

/* To generate row i, column j, start with j << (4*i) and apply the
 * reflected Castagnoli update (x >> 1) ^ ((x & 1) ? 0x82f63b78 : 0)
 * 8 * FX_CRC_LANE times. This advances an uncomplemented remainder. */
static uint32_t advance_lane(uint32_t crc)
{
    static const uint32_t shift[8][16] = {
        {0, 0xfe314258u, 0xf98ef241u, 0x07bfb019u, 0xf6f19273u, 0x08c0d02bu, 0x0f7f6032u, 0xf14e226au,
         0xe80f5217u, 0x163e104fu, 0x1181a056u, 0xefb0e20eu, 0x1efec064u, 0xe0cf823cu, 0xe7703225u, 0x1941707du},
        {0, 0xd5f2d2dfu, 0xae09d34fu, 0x7bfb0190u, 0x59ffd06fu, 0x8c0d02b0u, 0xf7f60320u, 0x2204d1ffu,
         0xb3ffa0deu, 0x660d7201u, 0x1df67391u, 0xc804a14eu, 0xea0070b1u, 0x3ff2a26eu, 0x4409a3feu, 0x91fb7121u},
        {0, 0x6213374du, 0xc4266e9au, 0xa63559d7u, 0x8da0abc5u, 0xefb39c88u, 0x4986c55fu, 0x2b95f212u,
         0x1ead217bu, 0x7cbe1636u, 0xda8b4fe1u, 0xb89878acu, 0x930d8abeu, 0xf11ebdf3u, 0x572be424u, 0x3538d369u},
        {0, 0x3d5a42f6u, 0x7ab485ecu, 0x47eec71au, 0xf5690bd8u, 0xc833492eu, 0x8fdd8e34u, 0xb287ccc2u,
         0xef3e6141u, 0xd26423b7u, 0x958ae4adu, 0xa8d0a65bu, 0x1a576a99u, 0x270d286fu, 0x60e3ef75u, 0x5db9ad83u},
        {0, 0xdb90b473u, 0xb2cd1e17u, 0x695daa64u, 0x60764adfu, 0xbbe6feacu, 0xd2bb54c8u, 0x092be0bbu,
         0xc0ec95beu, 0x1b7c21cdu, 0x72218ba9u, 0xa9b13fdau, 0xa09adf61u, 0x7b0a6b12u, 0x1257c176u, 0xc9c77505u},
        {0, 0x84355d8du, 0x0d86cdebu, 0x89b39066u, 0x1b0d9bd6u, 0x9f38c65bu, 0x168b563du, 0x92be0bb0u,
         0x361b37acu, 0xb22e6a21u, 0x3b9dfa47u, 0xbfa8a7cau, 0x2d16ac7au, 0xa923f1f7u, 0x20906191u, 0xa4a53c1cu},
        {0, 0x6c366f58u, 0xd86cdeb0u, 0xb45ab1e8u, 0xb535cb91u, 0xd903a4c9u, 0x6d591521u, 0x016f7a79u,
         0x6f87e1d3u, 0x03b18e8bu, 0xb7eb3f63u, 0xdbdd503bu, 0xdab22a42u, 0xb684451au, 0x02def4f2u, 0x6ee89baau},
        {0, 0xdf0fc3a6u, 0xbbf3f1bdu, 0x64fc321bu, 0x720b958bu, 0xad04562du, 0xc9f86436u, 0x16f7a790u,
         0xe4172b16u, 0x3b18e8b0u, 0x5fe4daabu, 0x80eb190du, 0x961cbe9du, 0x49137d3bu, 0x2def4f20u, 0xf2e08c86u},
    };
    uint32_t result = 0;
    for (unsigned i = 0; i < 8; ++i) {
        result ^= shift[i][crc & 15];
        crc >>= 4;
    }
    return result;
}

FX_CRC_TARGET
static uint32_t crc_hardware(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    while (n >= 3 * FX_CRC_LANE) {
        uint32_t b = 0, c = 0;
        for (size_t at = 0; at < FX_CRC_LANE; at += 8) {
            crc = FX_CRC_WORD(crc, fx_u64(p + at));
            b = FX_CRC_WORD(b, fx_u64(p + FX_CRC_LANE + at));
            c = FX_CRC_WORD(c, fx_u64(p + 2 * FX_CRC_LANE + at));
        }
        crc = advance_lane(advance_lane(crc) ^ b) ^ c;
        p += 3 * FX_CRC_LANE;
        n -= 3 * FX_CRC_LANE;
    }
    while (n >= 8) {
        crc = FX_CRC_WORD(crc, fx_u64(p));
        p += 8;
        n -= 8;
    }
    if (n & 4) {
        crc = FX_CRC_DWORD(crc, fx_u32(p));
        p += 4;
    }
    if (n & 2) {
        crc = FX_CRC_HALF(crc, (uint16_t)((unsigned)p[0] | (unsigned)p[1] << 8));
        p += 2;
    }
    if (n & 1) crc = FX_CRC_BYTE(crc, *p);
    return ~crc;
}
#endif

uint32_t fx_crc32c(uint32_t crc, const uint8_t *p, size_t n)
{
#if defined(FX_CRC_TARGET)
    static atomic_uint mode;
    unsigned selected = atomic_load_explicit(&mode, memory_order_relaxed);
    if (!selected) {
        selected = hardware_available() ? 2u : 1u;
        atomic_store_explicit(&mode, selected, memory_order_relaxed);
    }
    if (selected == 2) return crc_hardware(crc, p, n);
#endif
    return fx_crc32c_scalar(crc, p, n);
}
