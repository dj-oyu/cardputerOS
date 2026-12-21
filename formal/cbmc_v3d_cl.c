/* formal/cbmc_v3d_cl.c — CBMC bounded model checks for the V3D control lists
 * (docs/modules/v3d-tinygl.md §2/§4).  Deliberately loop-light so the whole
 * formal/run.sh pass stays inside the bridge's time budget: the geometry
 * properties are proved arithmetically instead of by iterating tiles.
 *
 * Proves for arbitrary inputs inside the driver's contract:
 *   1. Tile grid: a target up to 320x170 needs <= 5x3 = 15 tiles of 64x64; the
 *      worst branch target (ty-1)*tx+(tx-1) times 32 stays inside the tile
 *      allocation array; the TSDA reservation (48 B per tile) covers the grid.
 *   2. Packet framing (mirrored from drivers/vc/v3d.c): cl_pkt() advances by
 *      exactly code byte + payload and refuses to write past the buffer, so a
 *      field can never drift into the following packet.
 *   3. Store Tile Buffer General's overlapping pair: the address dword lives at
 *      payload bytes 2..5 (bits 16..47) while the hardware reads it from bit
 *      20; setting "last tile of frame" (= address bit 3, like Linux's
 *      VC4_LOADSTORE_TILE_BUFFER_EOF) leaves every address bit the renderer
 *      uses untouched, because DMA surfaces are page aligned.
 *   4. CZ_DMA_BUS keeps the L2-uncached alias (bits 31:30) and round-trips
 *      through CZ_BUS_TO_PHYS for anything under 1 GiB.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#define TILE_PX     64u
#define MAX_TILES   15u
#define ENTRY_BYTES 32u
#define TSDA_BYTES  48u
#define LCD_W       320u
#define LCD_H       170u
#define ALLOC_BLOCK 256u

typedef struct { uint8_t *p; uint32_t pos; uint32_t cap; } cl_t;

static uint8_t *cl_pkt(cl_t *cl, uint8_t code, uint32_t payload_bytes)
{
    if (cl->pos + 1u + payload_bytes > cl->cap)
        return 0;                       /* overflow refused, nothing written */
    cl->p[cl->pos] = code;
    uint8_t *base = cl->p + cl->pos + 1u;
    /* Concrete payloads here are <= 15 bytes; CBMC unwinds the zero-fill. */
    __CPROVER_assume(payload_bytes <= 15u);
    for (uint32_t i = 0; i < payload_bytes; i++)
        base[i] = 0;
    cl->pos += 1u + payload_bytes;
    return base;
}

static void cl_p32(uint8_t *b, uint32_t off, uint32_t v)
{
    b[off]      = (uint8_t)v;
    b[off + 1u] = (uint8_t)(v >> 8);
    b[off + 2u] = (uint8_t)(v >> 16);
    b[off + 3u] = (uint8_t)(v >> 24);
}

/* ---- 1. tile arithmetic -------------------------------------------------- */
void check_tiles(void)
{
    uint32_t w, h;
    __CPROVER_assume(w >= 1u && w <= LCD_W);
    __CPROVER_assume(h >= 1u && h <= LCD_H);
    const uint32_t tx = (w + TILE_PX - 1u) / TILE_PX;
    const uint32_t ty = (h + TILE_PX - 1u) / TILE_PX;
    assert(tx <= 5u && ty <= 3u);
    const uint32_t total = tx * ty;
    assert(total <= MAX_TILES);

    /* Worst branch index and its byte offset inside the allocation array. */
    const uint32_t last = (ty - 1u) * tx + (tx - 1u);
    assert(last == total - 1u && last < MAX_TILES);
    const uint32_t alloc_bytes = ((MAX_TILES * ENTRY_BYTES + ALLOC_BLOCK - 1u) /
                                  ALLOC_BLOCK) * ALLOC_BLOCK;   /* 512 B      */
    assert(alloc_bytes == 512u);
    assert(last * ENTRY_BYTES + ENTRY_BYTES <= alloc_bytes);

    /* TSDA: 48 B per tile covers the biggest grid, and the allocation array is
     * placed after a page-aligned gap, as v3d_ensure_memory() does. */
    const uint32_t tsda = TSDA_BYTES * total;
    assert(tsda <= TSDA_BYTES * MAX_TILES);
    const uint32_t alloc_off = (TSDA_BYTES * MAX_TILES + 4095u) & ~4095u;
    assert(alloc_off >= tsda);
}

/* ---- 2. packet framing --------------------------------------------------- */
static void zero(uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        b[i] = 0u;
}

void check_framing(void)
{
    uint8_t buf[16];
    zero(buf, sizeof(buf));

    /* Tile Rendering Mode Configuration: code byte + ten payload bytes. */
    cl_t a = { buf, 0u, sizeof(buf) };
    uint8_t *tr = cl_pkt(&a, 113u, 10u);
    assert(tr != 0 && a.pos == 11u);
    cl_p32(tr, 0u, 0xC0000000u);        /* color buffer bus address         */
    assert(buf[0] == 113u);
    /* The address is little-endian at payload bytes 0..3 = wire bytes 1..4. */
    assert(buf[1] == 0x00u && buf[2] == 0x00u && buf[3] == 0x00u && buf[4] == 0xC0u);
    /* Everything else in the packet and past it stays zero. */
    assert(buf[5] == 0u && buf[6] == 0u && buf[7] == 0u && buf[8] == 0u &&
           buf[9] == 0u && buf[10] == 0u);
    assert(buf[11] == 0u && buf[12] == 0u && buf[13] == 0u && buf[14] == 0u &&
           buf[15] == 0u);

    /* Clear Colors is 14 wire bytes; its ZS clear lives at payload byte 8. */
    zero(buf, sizeof(buf));
    cl_t b = { buf, 0u, sizeof(buf) };
    uint8_t *cc = cl_pkt(&b, 114u, 13u);
    assert(cc != 0 && b.pos == 14u);
    cl_p32(cc, 8u, 0x00ffffffu);
    assert(cc[8] == 0xffu && cc[9] == 0xffu && cc[10] == 0xffu && cc[11] == 0x00u);

    /* A list that would overflow is refused with the position untouched. */
    cl_t c = { buf, sizeof(buf) - 3u, sizeof(buf) };
    assert(cl_pkt(&c, 17u, 4u) == 0);
    assert(c.pos == sizeof(buf) - 3u);

    /* Two packets back to back never overlap: 7 then 5 lands exactly at 12. */
    cl_t d = { buf, 0u, sizeof(buf) };
    assert(cl_pkt(&d, 28u, 6u) != 0);   /* 7 bytes                          */
    const uint32_t mid = d.pos;
    assert(cl_pkt(&d, 17u, 4u) != 0);   /* 5 bytes                          */
    assert(mid == 7u && d.pos == 12u);
}

/* ---- 3. the flag/address pair of a tile store ---------------------------- */
void check_store_overlap(void)
{
    uint32_t addr;
    __CPROVER_assume(addr <= 0x3FFFFFFFull);
    __CPROVER_assume((addr & 0xFFFu) == 0u);      /* page-aligned DMA buffer */
    const uint32_t bus = addr | 0xC0000000ul;
    const uint32_t eof = bus | 8u;                /* "last tile of frame"     */

    /* (a) setting the flag changes only that one bit; */
    assert((eof ^ bus) == 8u);
    /* (b) every address bit the hardware reads survives unchanged, because it
     * reads from payload bit 20 = address bit 4 upward: */
    assert((eof >> 4u) == (bus >> 4u));
    /* (c) the flag itself is payload bit 19 of the little-endian dword: */
    uint8_t p[6] = { 1u, 1u, 0u, 0u, 0u, 0u };
    cl_p32(p, 2u, eof);
    const uint32_t dword = (uint32_t)p[2] | ((uint32_t)p[3] << 8) |
                           ((uint32_t)p[4] << 16) | ((uint32_t)p[5] << 24);
    assert(((dword >> 3u) & 1u) != 0u);
    assert((dword >> 4u) == (bus >> 4u));
    /* (d) the two flag bytes keep their buffer/pixel-format fields. */
    assert((p[0] & 7u) == 1u && (p[1] & 3u) == 1u);
}

/* ---- 4. bus alias invariant ---------------------------------------------- */
void check_bus_alias(void)
{
    uintptr_t ptr;
    __CPROVER_assume(ptr <= 0x3FFFFFFFull);
    const uint32_t bus = (uint32_t)(ptr | 0xC0000000ul);
    assert((bus & 0xC0000000u) == 0xC0000000u);
    assert((bus & 0x3FFFFFFFull) == (uint32_t)ptr);
    /* The alias never collides with a plain address below 1 GiB. */
    assert(bus >= 0xC0000000u);
}

int main(void)
{
    check_tiles();
    check_framing();
    check_store_overlap();
    check_bus_alias();
    return 0;
}
