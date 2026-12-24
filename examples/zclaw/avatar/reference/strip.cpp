// QEMU reference only. The test calls this on a single thread, with a
// synchronous RAM destination in place of a display driver.
#include "shapoco/gfx2d/strip_queue.hpp"
#include <string.h>
using namespace shapoco::gfx2d;

namespace {
constexpr int width = 304, height = 154;
constexpr auto format = PixelFormat::RGB565;
using Paint = void (*)(void *, uint16_t *, int, int);

struct Transfer {
    StripQueue queue;
    uint16_t *front;
    int next;
    bool valid;

    static void send(void *user, const Strip &s) {
        auto &t = *static_cast<Transfer *>(user);
        t.valid &= s.y == t.next && s.first == (s.y == 0) &&
                   s.last == (s.y + s.target.height == height);
        memcpy(t.front + s.y * width, s.target.pixels, s.bytes());
        t.next += s.target.height;
        // For DMA, signal this from the completion callback instead.
        t.queue.sent();
    }
};
}

// The benchmark shares a worst-case scratch array between all variants.
// A production port only needs pixelBytes(format, width, rows, count).
extern "C" int reference_frame(int rows, int count, void *user, Paint paint,
                                uint16_t *scratch, uint16_t *front) {
    if (!rows) {
        paint(user, scratch, 0, height);
        for (int y = 0; y < height; ++y)
            memcpy(front + y * width, scratch + y * width, width * sizeof(uint16_t));
        return 1;
    }
    if (rows < 1 || rows > 64 || count < 2 || count > 8 || rows * count > height)
        return 0;
    Transfer t{};
    t.front = front;
    t.valid = true;
    StripPort port{};
    port.user = &t;
    port.send = Transfer::send;
    if (!t.queue.init({format, width, (int16_t)rows, (int16_t)count, scratch, port}) ||
        !t.queue.beginFrame(0, 0, width, height)) return 0;
    for (;;) {
        Strip s;
        const auto status = t.queue.acquire(s);
        if (status == StripStatus::DONE) break;
        if (status == StripStatus::BUSY) {
            t.queue.waitFree();
            continue;
        }
        paint(user, static_cast<uint16_t *>(s.target.pixels), s.y, s.target.height);
        t.queue.commit(s);
    }
    t.queue.flush();
    return t.valid && t.next == height;
}
