// GX transfer engine: MemoryFill, DisplayTransfer and TextureCopy.
#include "gpu/pica.h"

namespace gpu {

#ifdef __SWITCH__
bool gl_memory_fill(u32 start, u32 end, u32 value, u32 control);
bool gl_texture_copy(u32 in_paddr, u32 out_paddr, u32 size, u32 in_width_gap, u32 out_width_gap);
#endif

void memory_fill(u32 start, u32 end, u32 value, u32 control) {
    if (!(control & 1)) return;
    ensure_init();
    raster_flush();
    metal_poll();
    u8 *s = pptr(start), *e = pptr(end - 1);
    if (!s || !e || end <= start) {
        LOG("gpu: bad memory fill %08x-%08x\n", start, end);
        return;
    }
    const u32 len = end - start;
#ifdef __WIIU__
    if (gx2_memory_fill(start, end, value, control)) {
        texcache_invalidate(start, len);
        return;
    }
#elif defined(__SWITCH__)
    if (gl_memory_fill(start, end, value, control)) {  // port/switch/gl_backend.cpp: a clear on the GPU, guest memory left as it was
        texcache_invalidate(start, len);
        return;
    }
#endif
    metal_guest_prewrite(start, len);
    if (control & 0x100) {
        for (u32 i = 0; i + 3 <= len; i += 3) {
            s[i] = value;
            s[i + 1] = value >> 8;
            s[i + 2] = value >> 16;
        }
    } else if (control & 0x200) {
        {
            const u32 v = le32(value);
            for (u32 i = 0; i + 4 <= len; i += 4) memcpy(s + i, &v, 4);
        }
    } else {
        const u16 v = le16((u16)value);
        for (u32 i = 0; i + 2 <= len; i += 2) memcpy(s + i, &v, 2);
    }
    texcache_invalidate(start, len);
    metal_guest_written(start, len);
}

// game L's title and save screens copy the finished screen to a texture and build its mipmaps this way, every frame. In a tile, a 2x2 block is
// four pixels in a row, and 16 of those averages fill a quarter of the output tile, so no pixel needs a position of its own. The average is per
// byte, so byte order doesn't matter.
static void halve_tiled_rgba8(const u8 *src, u8 *dst, u32 in_w, u32 out_w, u32 out_h) {
    for (u32 y = 0; y < out_h; y += 8)
        for (u32 x = 0; x < out_w; x += 8) {
            u32 *d = (u32 *)(dst + tiled_offset(x, y, out_w, 4));
            for (u32 q = 0; q < 4; q++) {
                const u32 *s = (const u32 *)(src + tiled_offset(2 * x + (q & 1) * 8, 2 * y + (q >> 1) * 8, in_w, 4));
                for (u32 i = 0; i < 16; i++, s += 4) {
                    const u32 even = (s[0] & 0xff00ff) + (s[1] & 0xff00ff) + (s[2] & 0xff00ff) + (s[3] & 0xff00ff);
                    const u32 odd = (s[0] >> 8 & 0xff00ff) + (s[1] >> 8 & 0xff00ff) + (s[2] >> 8 & 0xff00ff) + (s[3] >> 8 & 0xff00ff);
                    *d++ = (even >> 2 & 0xff00ff) | (odd << 6 & 0xff00ff00);
                }
            }
        }
}

void transfer_convert(const u8 *src, u8 *dst, u32 in_dims, u32 out_dims, u32 flags) {
    const u32 in_w = in_dims & 0xffff;
    const u32 out_w0 = out_dims & 0xffff, out_h0 = out_dims >> 16;
    const bool flip = flags & 1, in_linear = (flags >> 1) & 1;
    const bool dont_swizzle = (flags >> 5) & 1;
    const u32 in_fmt = (flags >> 8) & 7, out_fmt = (flags >> 12) & 7;
    const u32 scaling = (flags >> 24) & 3;
    const u32 ibpp = pixel_bytes(in_fmt), obpp = pixel_bytes(out_fmt);
    const u32 hs = scaling != 0 ? 1 : 0, vs = scaling == 2 ? 1 : 0;
    const u32 out_w = out_w0 >> hs, out_h = out_h0 >> vs;
    const bool halve = scaling == 2 && in_fmt == 0 && out_fmt == 0 && !flip && !in_linear && dont_swizzle && !(out_w & 7) && !(out_h & 7);
    if (halve) {
        halve_tiled_rgba8(src, dst, in_w, out_w, out_h);
        return;
    }
    for (u32 y = 0; y < out_h; y++) {
        const u32 iy = y << vs;
        const u32 oy = flip ? out_h - 1 - y : y;
        for (u32 x = 0; x < out_w; x++) {
            const u32 ix = x << hs;
            u32 so, doff;
            if (in_linear) {
                so = (ix + iy * in_w) * ibpp;
                doff = dont_swizzle ? (x + oy * out_w) * obpp : tiled_offset(x, oy, out_w, obpp);
            } else {
                so = tiled_offset(ix, iy, in_w, ibpp);
                doff = dont_swizzle ? tiled_offset(x, oy, out_w, obpp) : (x + oy * out_w) * obpp;
            }
            const u8 *sp = src + so;
            u32 c = decode_pixel(in_fmt, sp);
            if (scaling == 1) {
                u32 c1 = decode_pixel(in_fmt, sp + ibpp);
                u32 o = 0;
                for (u32 sh = 0; sh < 32; sh += 8)
                    o |= ((((c >> sh) & 255) + ((c1 >> sh) & 255)) / 2) << sh;
                c = o;
            } else if (scaling == 2) {
                u32 c1 = decode_pixel(in_fmt, sp + ibpp), c2 = decode_pixel(in_fmt, sp + 2 * ibpp),
                    c3 = decode_pixel(in_fmt, sp + 3 * ibpp);
                u32 o = 0;
                for (u32 sh = 0; sh < 32; sh += 8)
                    o |= ((((c >> sh) & 255) + ((c1 >> sh) & 255) + ((c2 >> sh) & 255) +
                           ((c3 >> sh) & 255)) / 4) << sh;
                c = o;
            }
            encode_pixel(out_fmt, c, dst + doff);
        }
    }
}

void display_transfer(u32 in_paddr, u32 out_paddr, u32 in_dims, u32 out_dims, u32 flags) {
    ensure_init();
    raster_flush();
    metal_poll();
    if (flags & 8) {
        LOG("gpu: display_transfer called with texture-copy flag, ignored\n");
        return;
    }
    const u32 in_w = in_dims & 0xffff, in_h = in_dims >> 16;
    const u32 out_w0 = out_dims & 0xffff, out_h0 = out_dims >> 16;
    if (!in_w || !in_h || !out_w0 || !out_h0) return;
    const bool flip = flags & 1, crop = (flags >> 2) & 1;
    const u32 in_fmt = (flags >> 8) & 7, out_fmt = (flags >> 12) & 7;
    const u32 scaling = (flags >> 24) & 3;
    if (in_fmt > 4 || out_fmt > 4 || scaling > 2) {
        LOG("gpu: unsupported display transfer flags %08x\n", flags);
        return;
    }
    const u32 ibpp = pixel_bytes(in_fmt), obpp = pixel_bytes(out_fmt);
    if (flip && crop) out_paddr += (in_w - out_w0) * (out_h0 - 1) * obpp;
    const u8 *src = pptr(in_paddr);
    u8 *dst = pptr(out_paddr);
    if (!src || !dst) {
        LOG("gpu: bad display transfer %08x -> %08x\n", in_paddr, out_paddr);
        return;
    }
    const u32 hs = scaling != 0 ? 1 : 0, vs = scaling == 2 ? 1 : 0;
    const u32 out_w = out_w0 >> hs, out_h = out_h0 >> vs;
    // from a render target the GPU is still drawing: finished asynchronously
    if (metal_defer_transfer(in_paddr, out_paddr, in_dims, out_dims, flags, out_w * out_h * obpp)) return;
    metal_guest_read(in_paddr, in_w * in_h * ibpp);
    const bool from_gpu = metal_gpu_made(in_paddr, in_w * in_h * ibpp);
    metal_guest_prewrite(out_paddr, out_w * out_h * obpp);
    transfer_convert(src, dst, in_dims, out_dims, flags);
    texcache_invalidate(out_paddr, out_w * out_h * obpp);
    metal_guest_written(out_paddr, out_w * out_h * obpp);
#ifdef __WIIU__
    gx2_copied_to_memory(out_paddr, out_w * out_h * obpp);
#endif
    if (from_gpu) metal_note_gpu_output(out_paddr, out_w * out_h * obpp);
    metal_display_transfer(in_paddr, out_paddr, in_dims, out_dims, flags);
}

void texture_copy(u32 in_paddr, u32 out_paddr, u32 size, u32 in_width_gap, u32 out_width_gap,
                  u32 flags) {
    (void)flags;
#ifdef __WIIU__
    if (gx2_skip_copies) return;
#endif
    ensure_init();
    raster_flush();
    metal_poll();
    const u8 *src = pptr(in_paddr);
    u8 *dst = pptr(out_paddr);
    if (!src || !dst) {
        LOG("gpu: bad texture copy %08x -> %08x\n", in_paddr, out_paddr);
        return;
    }
    u32 remaining = size & ~15u;
    if (!remaining) return;
#ifdef __WIIU__
    if (gxt()) LOG("[gxt] texture copy %08x -> %08x, size %x, gaps %08x %08x\n", in_paddr, out_paddr, size, in_width_gap, out_width_gap);
    if (gx2_texture_copy(in_paddr, out_paddr, size, in_width_gap, out_width_gap)) return;
#elif defined(__SWITCH__)
    if (gl_texture_copy(in_paddr, out_paddr, size, in_width_gap, out_width_gap)) {  // port/switch/gl_backend.cpp: a target copied on the GPU
        texcache_invalidate(out_paddr, size);
        return;
    }
#endif
    const u32 in_gap = (in_width_gap >> 16) * 16, out_gap = (out_width_gap >> 16) * 16;
    const u32 in_width = in_gap == 0 ? remaining : (in_width_gap & 0xffff) * 16;
    const u32 out_width = out_gap == 0 ? remaining : (out_width_gap & 0xffff) * 16;
    if (!in_width || !out_width) return;
    // the bytes from the first one copied to the last, gaps between rows included
    const u32 in_total = (remaining - 1) / in_width * (in_width + in_gap) + (remaining - 1) % in_width + 1;
    const u32 out_total = (remaining - 1) / out_width * (out_width + out_gap) + (remaining - 1) % out_width + 1;
    metal_guest_read(in_paddr, in_total);
    const bool from_gpu = metal_gpu_made(in_paddr, in_total);
    metal_guest_prewrite(out_paddr, out_total);
    u32 ri = in_width, ro = out_width;
    while (remaining) {
        u32 n = std::min({ri, ro, remaining});
        memmove(dst, src, n);
        src += n;
        dst += n;
        ri -= n;
        ro -= n;
        remaining -= n;
        if (!ri) {
            ri = in_width;
            src += in_gap;
        }
        if (!ro) {
            ro = out_width;
            dst += out_gap;
        }
    }
    texcache_invalidate(out_paddr, out_total);
    metal_guest_written(out_paddr, out_total);
#ifdef __WIIU__
    gx2_copied_to_memory(out_paddr, out_total);
#endif
    if (from_gpu) metal_note_gpu_output(out_paddr, out_total);
}

}  // namespace gpu
