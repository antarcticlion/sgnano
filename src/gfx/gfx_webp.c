// gfx の WebP（2026-12-05）: libwebp（third_party/libwebp、BSD 3 条項）で読み（非可逆・可逆・α・アニメは最初の 1 枚）と
// 書き出し（非可逆・可逆）。libwebp の確保は WEBP_SGNANO_ALLOC で gfx の口（PSRAM）へ向けてある。
#include "gfx/gfx_int.h"

#include <string.h>

#include "src/webp/decode.h"
#include "src/webp/demux.h"
#include "src/webp/encode.h"

// RGBA8888（gfx_alloc の置き場）を返す。アニメの WebP は最初の 1 枚（ANMF の中の VP8 / VP8L）を読む
uint8_t *gfx_webp_decode(const uint8_t *data, uint32_t size, int32_t *w, int32_t *h,
                         const char **why) {
    WebPBitstreamFeatures f;
    if (WebPGetFeatures(data, size, &f) != VP8_STATUS_OK) {
        if (why)
            *why = "broken WebP header";
        return NULL;
    }
    const uint8_t *src = data;
    size_t n = size;
    WebPDemuxer *dmx = NULL;
    WebPIterator it;
    bool have_it = false;
    if (f.has_animation) {
        WebPData wd = {data, size};
        dmx = WebPDemux(&wd);
        if (dmx && WebPDemuxGetFrame(dmx, 1, &it)) {
            src = it.fragment.bytes;
            n = it.fragment.size;
            have_it = true;
        }
        if (!have_it) {
            if (dmx)
                WebPDemuxDelete(dmx);
            if (why)
                *why = "cannot read the WebP animation";
            return NULL;
        }
    }
    int iw = 0, ih = 0;
    if (!WebPGetInfo(src, n, &iw, &ih) || iw <= 0 || ih <= 0 || iw > 8192 || ih > 8192) {
        if (have_it)
            WebPDemuxReleaseIterator(&it);
        if (dmx)
            WebPDemuxDelete(dmx);
        if (why)
            *why = "bad WebP size";
        return NULL;
    }
    const uint32_t bytes = (uint32_t)iw * (uint32_t)ih * 4u;
    uint8_t *out = gfx_alloc(bytes);
    if (out && !WebPDecodeRGBAInto(src, n, out, bytes, iw * 4)) {
        gfx_free(out);
        out = NULL;
        if (why)
            *why = "cannot decode the WebP image";
    } else if (!out && why)
        *why = "not enough memory for the WebP image";
    if (have_it)
        WebPDemuxReleaseIterator(&it);
    if (dmx)
        WebPDemuxDelete(dmx);
    if (out) {
        *w = iw;
        *h = ih;
    }
    return out;
}

// RGBA8888 を WebP に。quality 1〜100 は非可逆、101 は可逆。戻り値は gfx_alloc の置き場
uint8_t *gfx_webp_encode(const uint8_t *rgba, int32_t w, int32_t h, int quality, uint32_t *len,
                         const char **why) {
    uint8_t *out = NULL;
    size_t n;
    if (quality > 100)
        n = WebPEncodeLosslessRGBA(rgba, w, h, w * 4, &out);
    else
        n = WebPEncodeRGBA(rgba, w, h, w * 4, (float)(quality > 0 ? quality : 90), &out);
    if (!n || !out) {
        if (why)
            *why = "cannot encode the WebP image";
        return NULL;
    }
    // WebPFree は libwebp の確保（= gfx_free）と同じ口なので、そのまま呼び手へ渡せる
    *len = (uint32_t)n;
    return out;
}
