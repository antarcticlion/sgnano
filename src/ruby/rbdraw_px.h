// FrameBuffer の描画の本体（2026-10-17、rbdraw.h から 2 回取り込む）。PIX = 画素の型、PX(name) = 関数の名前、RBDRAW_BYTES = 1 画素のバイト数。
// 16 ビット（RGB555、名前はそのまま）と 8 ビット（CLUT8、名前の後に 8）と 4 ビット（CLUT4、名前の後に 4。RBDRAW_OWN_MEM で線・三角形・塗りだけ）。見出しの守りは付けない（2 回取り込むため）

#ifndef RBDRAW_OWN_MEM // 4 ビット（CLUT4）は点・横線・縦線を rbdraw.h で別に書く（1 バイトに 2 画素）
static inline void PX(put)(PIX *fb, int32_t x, int32_t y, PIX c) {
    if ((((uint32_t)x < (uint32_t)RBM_W) && ((uint32_t)y < (uint32_t)RBM_H)))
        fb[((y * RBM_W) + x)] = c;
}

static inline void PX(hline)(PIX *fb, int32_t x0, int32_t x1, int32_t y,
                             PIX c) {
    if (((uint32_t)y >= (uint32_t)RBM_H))
        return;
    if ((x0 > x1)) {
        const int32_t t = x0;
        x0 = x1;
        x1 = t;
    }
    if ((x0 < 0))
        x0 = 0;
    if ((x1 >= RBM_W))
        x1 = ((RBM_W - 1));
    PIX *p = (((fb + (y * RBM_W)) + x0));
    int32_t n = (((x1 - x0) + 1));
    if ((n <= 0))
        return;
#if RBDRAW_BYTES == 2
    // PSRAM（キャッシュを通らない窓）へは 1 回の書き込みが重いので、2 画素ずつ 32 ビットで書く（全面の clear が 51ms -> 半分ほどに）
    if ((((uintptr_t)p & 2u) != 0)) {
        *p++ = c;
        n--;
    }
    uint32_t *q = (uint32_t *)(void *)p;
    const uint32_t cc = (((uint32_t)c | ((uint32_t)c << 16)));
    for (; (n >= 2); (n -= 2))
        *q++ = cc;
    if (n)
        *(uint16_t *)(void *)q = c;
#else
    memset(p, c, (size_t)n); // CLUT8: 1 画素 1 バイト
#endif
}

static inline void PX(vline)(PIX *fb, int32_t x, int32_t y0, int32_t y1,
                             PIX c) {
    if (((uint32_t)x >= (uint32_t)RBM_W))
        return;
    if ((y0 > y1)) {
        const int32_t t = y0;
        y0 = y1;
        y1 = t;
    }
    if ((y0 < 0))
        y0 = 0;
    if ((y1 >= RBM_H))
        y1 = ((RBM_H - 1));
    for (int32_t y = y0; (y <= y1); (y++))
        fb[((y * RBM_W) + x)] = c;
}

#endif

static inline void PX(line)(PIX *fb, int32_t x0, int32_t y0, int32_t x1,
                            int32_t y1, PIX c) { // ブレゼンハム
    x0 = clampc(x0);
    y0 = clampc(y0);
    x1 = clampc(x1);
    y1 = clampc(y1);
    if ((y0 == y1)) {
        PX(hline)(fb, x0, x1, y0, c);
        return;
    }
    if ((x0 == x1)) {
        PX(vline)(fb, x0, y0, y1, c);
        return;
    }
    const int32_t dx = abs((x1 - x0)), dy = (-abs((y1 - y0))),
                  sx = (((x0 < x1) ? 1 : -1)), sy = (((y0 < y1) ? 1 : -1));
    int32_t err = ((dx + dy));
    for (;;) {
        PX(put)(fb, x0, y0, c);
        if (((x0 == x1) && (y0 == y1)))
            break;
        const int32_t e2 = ((2 * err));
        if ((e2 >= dy)) {
            err += dy;
            x0 += sx;
        }
        if ((e2 <= dx)) {
            err += dx;
            y0 += sy;
        }
    }
}

static inline void PX(fill)(PIX *fb, int32_t x, int32_t y, int32_t w, int32_t h,
                            PIX c) {
    if (((w <= 0) || (h <= 0)))
        return;
    int32_t x1 = (((x + w) - 1)), y1 = (((y + h) - 1));
    if ((x < 0))
        x = 0;
    if ((y < 0))
        y = 0;
    if ((x1 >= RBM_W))
        x1 = ((RBM_W - 1));
    if ((y1 >= RBM_H))
        y1 = ((RBM_H - 1));
    for (int32_t yy = y; (yy <= y1); (yy++)) {
        PX(hline)(fb, x, x1, yy, c);
        rbm_poll();
    }
}

// ---- 三角形（2026-10-16）----
// 外枠: 3 本の線
static inline void PX(tri)(PIX *fb, int32_t x0, int32_t y0, int32_t x1,
                           int32_t y1, int32_t x2, int32_t y2, PIX c) {
    PX(line)(fb, x0, y0, x1, y1, c);
    PX(line)(fb, x1, y1, x2, y2, c);
    PX(line)(fb, x2, y2, x0, y0, c);
}
// 塗りつぶし: 頂点を y で並べ、走査線ごとに長い辺（上から下）と短い辺の x を求めて hline。最後に外枠も描く
// （細い三角形でも、line で描いた辺と同じ画素まで埋まり、隙間が出ないように）
static inline void PX(fill_tri)(PIX *fb, int32_t x0, int32_t y0, int32_t x1,
                                int32_t y1, int32_t x2, int32_t y2, PIX c) {
    x0 = clampc(x0);
    y0 = clampc(y0);
    x1 = clampc(x1);
    y1 = clampc(y1);
    x2 = clampc(x2);
    y2 = clampc(y2);
    int32_t t;
    if ((y1 < y0)) {
        t = y0;
        y0 = y1;
        y1 = t;
        t = x0;
        x0 = x1;
        x1 = t;
    }
    if ((y2 < y0)) {
        t = y0;
        y0 = y2;
        y2 = t;
        t = x0;
        x0 = x2;
        x2 = t;
    }
    if ((y2 < y1)) {
        t = y1;
        y1 = y2;
        y2 = t;
        t = x1;
        x1 = x2;
        x2 = t;
    }
    const int32_t ya = (((y0 < 0) ? 0 : y0)),
                  yb = (((y2 >= RBM_H) ? (RBM_H - 1) : y2));
    if ((y0 == y2)) { // 横 1 列
        int32_t lo = x0, hi = x0;
        if ((x1 < lo))
            lo = x1;
        if ((x1 > hi))
            hi = x1;
        if ((x2 < lo))
            lo = x2;
        if ((x2 > hi))
            hi = x2;
        PX(hline)(fb, lo, hi, y0, c);
        return;
    }
    for (int32_t y = ya; (y <= yb); (y++)) {
        const int32_t xa = lerp_round(x0, x2, (y - y0), (y2 - y0));
        const int32_t xb =
            (((y < y1) ? lerp_round(x0, x1, (y - y0), (y1 - y0))
                       : ((y2 > y1) ? lerp_round(x1, x2, (y - y1), (y2 - y1))
                                    : x1)));
        PX(hline)(fb, xa, xb, y, c);
        rbm_poll();
    }
    PX(tri)(fb, x0, y0, x1, y1, x2, y2, c);
}

#ifndef RBDRAW_OWN_MEM // 転送も 4 ビットは rbdraw.h で別に
// ---- 矩形ブロック転送（2026-10-16）----
// src の (sx, sy) から w x h を dst の (dx, dy) へ写す。範囲の外は写さない（元・先とも切り取る）。dst と src が同じページで重なってもよい
// （memmove と同じく、重なる向きに合わせて行・画素の順を変える）。key >= 0 なら、その色の画素は写さない（透明色）
static inline void PX(blit)(PIX *dst, const PIX *src, int32_t sx, int32_t sy,
                            int32_t w, int32_t h, int32_t dx, int32_t dy,
                            int32_t key) {
    if ((sx < 0)) {
        w += sx;
        dx -= sx;
        sx = 0;
    }
    if ((sy < 0)) {
        h += sy;
        dy -= sy;
        sy = 0;
    }
    if ((dx < 0)) {
        w += dx;
        sx -= dx;
        dx = 0;
    }
    if ((dy < 0)) {
        h += dy;
        sy -= dy;
        dy = 0;
    }
    if (((sx + w) > RBM_W))
        w = ((RBM_W - sx));
    if (((sy + h) > RBM_H))
        h = ((RBM_H - sy));
    if (((dx + w) > RBM_W))
        w = ((RBM_W - dx));
    if (((dy + h) > RBM_H))
        h = ((RBM_H - dy));
    if (((w <= 0) || (h <= 0)))
        return;
    const bool up = (((dst == src) && (dy > sy))); // 下へ写す: 下の行から
    for (int32_t i = 0; (i < h); (i++)) {
        const int32_t r = ((up ? ((h - 1) - i) : i));
        PIX *d = (((dst + ((dy + r) * RBM_W)) + dx));
        const PIX *s = (((src + ((sy + r) * RBM_W)) + sx));
        rbm_poll();
        if ((key < 0)) {
            memmove(d, s, ((size_t)w * RBDRAW_BYTES));
            continue;
        }
        if ((((dst == src) && (dy == sy)) && (dx > sx))) {
            for (int32_t k = (w - 1); (k >= 0); (k--))
                if (s[k] != (PIX)key)
                    d[k] = s[k];
            // 右へ写す: 右から
        } else
            for (int32_t k = 0; (k < w); (k++))
                if (s[k] != (PIX)key)
                    d[k] = s[k];
    }
}
// (x, y) から w x h を out へ（行の順。RGB555 は 1 画素 2 バイト・下位バイトが先、CLUT8 は 1 バイト。Ruby の String は 2 バイトの境に
// 揃っていないので、バイトで扱う）。範囲の外は 0
static inline void PX(get_block)(const PIX *fb, int32_t x, int32_t y, int32_t w,
                                 int32_t h, uint8_t *out) {
    for (int32_t r = 0; (r < h); (r++), rbm_poll())
        for (int32_t k = 0; (k < w); (k++)) {
            const int32_t xx = ((x + k)), yy = ((y + r));
            const PIX v = (((((uint32_t)xx < (uint32_t)RBM_W) &&
                             ((uint32_t)yy < (uint32_t)RBM_H))
                                ? fb[((yy * RBM_W) + xx)]
                                : 0u));
            uint8_t *o = ((
                out + ((((size_t)r * (size_t)w) + (size_t)k) * RBDRAW_BYTES)));
            o[0] = (uint8_t)v;
#if RBDRAW_BYTES == 2
            o[1] = (uint8_t)(v >> 8);
#endif
        }
}
// in（w x h、get_block と同じ形）を (x, y) へ。範囲の外と、key >= 0 ならその色の画素は書かない
static inline void PX(put_block)(PIX *fb, int32_t x, int32_t y, int32_t w,
                                 int32_t h, const uint8_t *in, int32_t key) {
    // 透過色なし・画面内なら行ごとの memcpy で済む（SGX の 8bpp→RGB555 の
    // 全画面転送が 16 行ずつ来る。2026-11-09）
    if ((((((key < 0) && (x >= 0)) && (y >= 0)) && ((x + w) <= RBM_W)) &&
         ((y + h) <= RBM_H))) {
        for (int32_t r = 0; (r < h); (r++)) {
            rbm_poll();
            memcpy(((fb + ((size_t)(y + r) * RBM_W)) + x),
                   (in + (((size_t)r * (size_t)w) * RBDRAW_BYTES)),
                   ((size_t)w * RBDRAW_BYTES));
        }
        return;
    }
    for (int32_t r = 0; (r < h); (r++)) {
        const int32_t yy = ((y + r));
        rbm_poll();
        if (((uint32_t)yy >= (uint32_t)RBM_H))
            continue;
        for (int32_t k = 0; (k < w); (k++)) {
            const int32_t xx = ((x + k));
            const uint8_t *p =
                ((in + ((((size_t)r * (size_t)w) + (size_t)k) * RBDRAW_BYTES)));
#if RBDRAW_BYTES == 2
            const PIX v = (PIX)((p[0] | (p[1] << 8)));
#else
            const PIX v = p[0];
#endif
            if ((uint32_t)xx < (uint32_t)RBM_W && (key < 0 || v != (PIX)key))
                fb[((yy * RBM_W) + xx)] = v;
        }
    }
}
#endif
