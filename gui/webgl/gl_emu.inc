/* Single-sample coverage for emulation and unaligned render targets. The rest of the resolve
 * (including interpolation and depth/stencil operations) is shared. */
static void emu_coverage(const screen_vertex *v, u16 *coverage, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    memset(coverage, 0, (size_t)w * h * sizeof(*coverage));
    const int x[] = {v[0].v.xs, v[1].v.xs, v[2].v.xs};
    const int y[] = {v[0].v.ys, v[1].v.ys, v[2].v.ys};
    const i64 area = (i64)(x[1]-x[0]) * (y[2]-y[0]) - (i64)(y[1]-y[0]) * (x[2]-x[0]);
    if (!area) return;
    const int sign = area > 0 ? 1 : -1;
    int left = CZ_MAX(0, CZ_MIN(x[0], CZ_MIN(x[1], x[2]))) / 16;
    int top = CZ_MAX(0, CZ_MIN(y[0], CZ_MIN(y[1], y[2]))) / 16;
    int right = CZ_MIN(w, (CZ_MAX(x[0], CZ_MAX(x[1], x[2])) + 15) / 16);
    int bottom = CZ_MIN(h, (CZ_MAX(y[0], CZ_MAX(y[1], y[2])) + 15) / 16);
    if (left >= right || top >= bottom) return;

    /* Normalize to clockwise in top-down framebuffer coordinates. Bias
     * bottom/right edges by one subpixel-area unit to exclude exact ties.
     * Differences of signed 12.4 coordinates can need 17 bits. */
    i64 edge[3];
    int step_x[3], step_y[3];
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3;
        int dx = sign * (x[j] - x[i]), dy = sign * (y[j] - y[i]);
        bool inclusive = dy < 0 || (dy == 0 && dx > 0);
        edge[i] = (i64)dx * (top * 16 + 8 - y[i]) -
                  (i64)dy * (left * 16 + 8 - x[i]) - !inclusive;
        step_x[i] = -16 * dy;
        step_y[i] = 16 * dx;
    }
    for (int row = top; row < bottom; row++) {
        u16 *out = coverage + (size_t)row * w;
        i64 a = edge[0], b = edge[1], c = edge[2];
        for (int col = left; col < right; col++) {
            if ((a | b | c) >= 0) out[col] = 0xffff;
            a += step_x[0];
            b += step_x[1];
            c += step_x[2];
        }
        for (int i = 0; i < 3; i++) edge[i] += step_y[i];
    }
}
