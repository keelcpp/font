#include "keel/font.h"
#include "keel/arena.h"
#include "keel/fs.h"
#include "keel/math.h"
#include "keel/algo.h"

namespace keel::font {

namespace {

[[nodiscard]] constexpr keel::u32 popcount8(keel::u32 v) noexcept {
    keel::u32 c = 0u;
    v &= 0xFFu;
    while (v != 0u) {
        c += (v & 1u);
        v >>= 1u;
    }
    return c;
}

[[nodiscard]] constexpr keel::i32 cff_subr_bias(keel::u32 count) noexcept {
    if (count < 1240u) return 107;
    if (count < 33900u) return 1131;
    return 32768;
}

[[nodiscard]] constexpr bool is_near_int(keel::f32 v, keel::f32 eps = 0.08f) noexcept {
    return keel::abs(v - keel::round(v)) <= eps;
}

void append_utf8(keel::SmallString<64>& dst, keel::u32 cp) noexcept {
    if (cp == 0u) return;
    if (cp < 0x80u) {
        if (dst.size() + 1u < 64u) dst.push_back(keel::as<char>(cp));
    } else if (cp < 0x800u) {
        if (dst.size() + 2u < 64u) {
            dst.push_back(keel::as<char>(0xC0u | (cp >> 6u)));
            dst.push_back(keel::as<char>(0x80u | (cp & 0x3Fu)));
        }
    } else if (cp < 0x10000u) {
        if (dst.size() + 3u < 64u) {
            dst.push_back(keel::as<char>(0xE0u | (cp >> 12u)));
            dst.push_back(keel::as<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
            dst.push_back(keel::as<char>(0x80u | (cp & 0x3Fu)));
        }
    } else if (cp <= 0x10FFFFu) {
        if (dst.size() + 4u < 64u) {
            dst.push_back(keel::as<char>(0xF0u | (cp >> 18u)));
            dst.push_back(keel::as<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
            dst.push_back(keel::as<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
            dst.push_back(keel::as<char>(0x80u | (cp & 0x3Fu)));
        }
    }
}

// ==============================================================================
// Exact Analytical Signed-Area Scanline Rasterizer
// ==============================================================================

void rasterize_edge(
    keel::f32* deltaBuf,
    keel::u32 width,
    keel::u32 height,
    keel::u32 stride,
    keel::f32 x0,
    keel::f32 y0,
    keel::f32 x1,
    keel::f32 y1
) noexcept {
    if (y0 == y1) {
        return;
    }

    keel::f32 dir = 1.0f;
    if (y0 > y1) {
        const keel::f32 tx = x0; x0 = x1; x1 = tx;
        const keel::f32 ty = y0; y0 = y1; y1 = ty;
        dir = -1.0f;
    }

    const keel::f32 fH = keel::as<keel::f32>(height);
    if (y1 <= 0.0f || y0 >= fH) {
        return;
    }

    const keel::f32 dxDy = (x1 - x0) / (y1 - y0);
    const keel::f32 fW = keel::as<keel::f32>(width);

    const keel::i32 rowStart = keel::max(0, keel::floor_i32(y0));
    const keel::i32 rowEnd = keel::min(keel::as<keel::i32>(height) - 1, keel::ceil_i32(y1) - 1);

    for (keel::i32 row = rowStart; row <= rowEnd; ++row) {
        const keel::f32 fRow = keel::as<keel::f32>(row);
        const keel::f32 sy0 = keel::max(y0, fRow);
        const keel::f32 sy1 = keel::min(y1, fRow + 1.0f);
        if (sy1 <= sy0) {
            continue;
        }

        const keel::f32 dy = (sy1 - sy0) * dir;
        keel::f32 sx0 = x0 + (sy0 - y0) * dxDy;
        keel::f32 sx1 = x0 + (sy1 - y0) * dxDy;
        if (sx0 > sx1) {
            const keel::f32 tmp = sx0; sx0 = sx1; sx1 = tmp;
        }

        keel::f32* rowBuf = deltaBuf + keel::as<keel::usize>(row) * keel::as<keel::usize>(stride);

        if (sx1 <= 0.0f) {
            rowBuf[0] += dy;
            continue;
        }
        if (sx0 >= fW) {
            continue;
        }

        const keel::i32 col0 = keel::floor_i32(sx0);
        const keel::i32 col1 = keel::floor_i32(sx1);

        if (col0 == col1) {
            if (col0 >= 0 && col0 < keel::as<keel::i32>(width)) {
                const keel::f32 mid = 0.5f * (sx0 + sx1) - keel::as<keel::f32>(col0);
                const keel::f32 area = dy * (1.0f - mid);
                rowBuf[col0] += area;
                rowBuf[col0 + 1] += dy - area;
            }
            continue;
        }

        const keel::f32 invSpanX = 1.0f / (sx1 - sx0);
        if (sx0 < 0.0f) {
            rowBuf[0] += dy * ((0.0f - sx0) * invSpanX);
        }

        const keel::i32 cStart = keel::max(0, col0);
        const keel::i32 cEnd = keel::min(keel::as<keel::i32>(width) - 1, col1);
        for (keel::i32 c = cStart; c <= cEnd; ++c) {
            const keel::f32 fc = keel::as<keel::f32>(c);
            const keel::f32 cx0 = keel::max(sx0, fc);
            const keel::f32 cx1 = keel::min(sx1, fc + 1.0f);
            if (cx1 <= cx0) {
                continue;
            }
            const keel::f32 partDy = dy * ((cx1 - cx0) * invSpanX);
            const keel::f32 mid = 0.5f * (cx0 + cx1) - fc;
            const keel::f32 area = partDy * (1.0f - mid);
            rowBuf[c] += area;
            rowBuf[c + 1] += partDy - area;
        }
    }
}

/// FreeType FT_Outline_EmboldenXY-style contour normal offset in isotropic Y-up font units.
/// Thickens vertical, horizontal, and diagonal strokes symmetrically before blue-zone hinting
/// and analytical scanline rasterization (zero bitmap smearing or clogged small-size counters).
void apply_outline_embolden_y_up(
    keel::Array<keel::f32>& ptsX,
    keel::Array<keel::f32>& ptsY,
    const keel::Array<keel::u16>& endPts,
    keel::f32 strengthX,
    keel::f32 strengthY,
    keel::Array<keel::f32>& scratchBuf
) noexcept {
    const keel::u32 numPts = keel::as<keel::u32>(ptsX.size());
    if (numPts < 3u || endPts.empty() || (strengthX <= 0.0f && strengthY <= 0.0f)) {
        return;
    }

    // Determine global outline orientation via total signed area (Y-up: TrueType CW < 0, CFF CCW > 0)
    keel::f32 signedArea2 = 0.0f;
    keel::u32 startIdx = 0u;
    for (keel::usize c = 0u; c < endPts.size(); ++c) {
        const keel::u32 endIdx = endPts[c];
        if (endIdx >= numPts || endIdx < startIdx) break;
        const keel::u32 count = endIdx - startIdx + 1u;
        if (count >= 3u) {
            for (keel::u32 i = 0u; i < count; ++i) {
                const keel::u32 a = startIdx + i;
                const keel::u32 b = startIdx + ((i + 1u) % count);
                signedArea2 += ptsX[a] * ptsY[b] - ptsX[b] * ptsY[a];
            }
        }
        startIdx = endIdx + 1u;
    }
    if (keel::abs(signedArea2) < 1.0e-3f) {
        return;
    }

    // For CW outer contours (signedArea2 < 0 in Y-up), outward normal of edge (dx, dy) is (-dy, +dx).
    const keel::f32 orient = (signedArea2 < 0.0f) ? 1.0f : -1.0f;

    scratchBuf.resize(keel::as<keel::usize>(numPts) * 2u);
    keel::f32* origX = scratchBuf.data();
    keel::f32* origY = scratchBuf.data() + numPts;
    keel::copy_n(ptsX.data(), keel::as<keel::usize>(numPts), origX);
    keel::copy_n(ptsY.data(), keel::as<keel::usize>(numPts), origY);

    startIdx = 0u;
    for (keel::usize c = 0u; c < endPts.size(); ++c) {
        const keel::u32 endIdx = endPts[c];
        if (endIdx >= numPts || endIdx < startIdx) break;
        const keel::u32 count = endIdx - startIdx + 1u;
        if (count < 3u) {
            startIdx = endIdx + 1u;
            continue;
        }

        for (keel::u32 i = 0u; i < count; ++i) {
            const keel::u32 idx = startIdx + i;
            const keel::f32 cx = origX[idx];
            const keel::f32 cy = origY[idx];

            // Incoming non-degenerate edge
            keel::f32 inDx = 0.0f, inDy = 0.0f, inLen = 0.0f;
            for (keel::u32 step = 1u; step < count; ++step) {
                const keel::u32 p = startIdx + ((i + count - step) % count);
                const keel::f32 dx = cx - origX[p];
                const keel::f32 dy = cy - origY[p];
                const keel::f32 len = keel::sqrt(dx * dx + dy * dy);
                if (len > 1.0e-3f) {
                    inDx = dx / len;
                    inDy = dy / len;
                    inLen = len;
                    break;
                }
            }

            // Outgoing non-degenerate edge
            keel::f32 outDx = 0.0f, outDy = 0.0f, outLen = 0.0f;
            for (keel::u32 step = 1u; step < count; ++step) {
                const keel::u32 n = startIdx + ((i + step) % count);
                const keel::f32 dx = origX[n] - cx;
                const keel::f32 dy = origY[n] - cy;
                const keel::f32 len = keel::sqrt(dx * dx + dy * dy);
                if (len > 1.0e-3f) {
                    outDx = dx / len;
                    outDy = dy / len;
                    outLen = len;
                    break;
                }
            }

            keel::f32 ox = 0.0f;
            keel::f32 oy = 0.0f;
            if (inLen > 0.0f && outLen > 0.0f) {
                const keel::f32 nInX = -inDy * orient;
                const keel::f32 nInY = inDx * orient;
                const keel::f32 nOutX = -outDy * orient;
                const keel::f32 nOutY = outDx * orient;
                const keel::f32 bx = nInX + nOutX;
                const keel::f32 by = nInY + nOutY;
                const keel::f32 denom = 1.0f + (nInX * nOutX + nInY * nOutY);
                if (denom > 0.25f) {
                    ox = bx / denom;
                    oy = by / denom;
                    // Clamp miter length on acute vertices (V, A, M, N, W) to prevent spikes
                    const keel::f32 mLen = keel::sqrt(ox * ox + oy * oy);
                    if (mLen > 1.45f) {
                        const keel::f32 inv = 1.45f / mLen;
                        ox *= inv;
                        oy *= inv;
                    }
                } else {
                    const keel::f32 bLen = keel::sqrt(bx * bx + by * by);
                    if (bLen > 1.0e-4f) {
                        ox = bx / bLen;
                        oy = by / bLen;
                    } else {
                        ox = nInX;
                        oy = nInY;
                    }
                }
            }

            // Shift +strengthX so left sidebearing stays anchored, and +strengthY so baseline stays locked at 0
            ptsX[idx] = cx + ox * strengthX + strengthX;
            ptsY[idx] = cy + oy * strengthY + strengthY;
        }
        startIdx = endIdx + 1u;
    }
}

void apply_synthetic_bold_dilation(
    keel::Array<keel::f32>& cov,
    keel::Array<keel::f32>& rowCopy,
    keel::u32 width,
    keel::u32 height,
    keel::f32 radiusX,
    keel::f32 radiusY
) {
    if (width == 0u || height == 0u) {
        return;
    }

    if (radiusX > 0.01f) {
        const keel::i32 intR = keel::floor_i32(radiusX);
        const keel::f32 frac = radiusX - keel::as<keel::f32>(intR);
        rowCopy.resize(width);
        for (keel::u32 y = 0u; y < height; ++y) {
            keel::f32* row = cov.data() + keel::as<keel::usize>(y) * keel::as<keel::usize>(width);
            // Step 1: exact integer horizontal dilation by intR into rowCopy
            for (keel::u32 x = 0u; x < width; ++x) {
                keel::f32 m = row[x];
                const keel::i32 xi = keel::as<keel::i32>(x);
                for (keel::i32 k = 1; k <= intR && (xi - k) >= 0; ++k) {
                    const keel::f32 s = row[keel::as<keel::usize>(xi - k)];
                    if (s > m) m = s;
                }
                rowCopy[x] = m;
            }
            // Step 2: analytical fractional rightward edge shift with carry-overflow
            // (avoids 2-pixel blurry ghost ramps on anti-aliased right edges)
            if (frac > 0.001f) {
                keel::f32 carry = 0.0f;
                for (keel::u32 x = 0u; x < width; ++x) {
                    const keel::f32 cur = rowCopy[x];
                    const keel::f32 prev = (x > 0u) ? rowCopy[x - 1u] : 0.0f;
                    if (carry > 0.0f) {
                        row[x] = keel::min(1.0f, cur + carry);
                        carry = 0.0f;
                    } else if (prev > cur) {
                        const keel::f32 combined = cur + prev * frac;
                        if (combined > 1.0f) {
                            row[x] = 1.0f;
                            carry = combined - 1.0f;
                        } else {
                            row[x] = combined;
                        }
                    } else {
                        row[x] = cur;
                    }
                }
            } else {
                keel::copy_n(rowCopy.data(), keel::as<keel::usize>(width), row);
            }
        }
    }

    if (radiusY > 0.01f && height > 1u) {
        const keel::f32 fy = keel::clamp(radiusY, 0.0f, 1.0f);
        for (keel::u32 y = 0u; y + 1u < height; ++y) {
            keel::f32* dstRow = cov.data() + keel::as<keel::usize>(y) * keel::as<keel::usize>(width);
            const keel::f32* belowRow = cov.data() + keel::as<keel::usize>(y + 1u) * keel::as<keel::usize>(width);
            for (keel::u32 x = 0u; x < width; ++x) {
                const keel::f32 v = belowRow[x] * fy;
                if (v > dstRow[x]) {
                    dstRow[x] = v;
                }
            }
        }
    }
}

// ==============================================================================
// OpenType `gvar` IUP (Interpolated Untouched Points) Helper
// ==============================================================================

void apply_iup_axis(
    const keel::Array<keel::i32>& origCoord,
    keel::Array<keel::f32>& tupleDelta,
    const keel::Array<keel::u8>& touched,
    keel::u32 startIdx,
    keel::u32 endIdx
) noexcept {
    const keel::u32 count = endIdx - startIdx + 1u;
    if (count < 2u) return;

    keel::u32 firstTouched = 0xFFFFFFFFu;
    keel::u32 touchedCount = 0u;
    for (keel::u32 i = startIdx; i <= endIdx; ++i) {
        if (touched[i] != 0u) {
            if (firstTouched == 0xFFFFFFFFu) firstTouched = i;
            ++touchedCount;
        }
    }
    if (touchedCount == 0u || touchedCount == count) {
        return;
    }
    if (touchedCount == 1u) {
        const keel::f32 d = tupleDelta[firstTouched];
        for (keel::u32 i = startIdx; i <= endIdx; ++i) {
            tupleDelta[i] = d;
        }
        return;
    }

    keel::u32 pA = firstTouched;
    for (;;) {
        // Find next touched point wrapping around the contour
        keel::u32 pB = pA;
        for (keel::u32 step = 1u; step <= count; ++step) {
            const keel::u32 cand = startIdx + ((pA - startIdx + step) % count);
            if (touched[cand] != 0u) {
                pB = cand;
                break;
            }
        }

        const keel::f32 cA = keel::as<keel::f32>(origCoord[pA]);
        const keel::f32 cB = keel::as<keel::f32>(origCoord[pB]);
        const keel::f32 dA = tupleDelta[pA];
        const keel::f32 dB = tupleDelta[pB];
        const keel::f32 cMin = keel::min(cA, cB);
        const keel::f32 cMax = keel::max(cA, cB);

        for (keel::u32 step = 1u; step < count; ++step) {
            const keel::u32 q = startIdx + ((pA - startIdx + step) % count);
            if (q == pB) break;
            const keel::f32 cQ = keel::as<keel::f32>(origCoord[q]);
            if (cA == cB) {
                tupleDelta[q] = (dA == dB) ? dA : 0.0f;
            } else if (cQ <= cMin) {
                tupleDelta[q] = (cA < cB) ? dA : dB;
            } else if (cQ >= cMax) {
                tupleDelta[q] = (cA > cB) ? dA : dB;
            } else {
                const keel::f32 t = (cQ - cA) / (cB - cA);
                tupleDelta[q] = dA + t * (dB - dA);
            }
        }

        pA = pB;
        if (pA == firstTouched) break;
    }
}

} // namespace

// ==============================================================================
// RasterScratch
// ==============================================================================

RasterScratch::RasterScratch() noexcept : RasterScratch(nullptr) {}

RasterScratch::RasterScratch(Allocator* alloc) noexcept
    : allocator(alloc),
      segments(alloc),
      delta_buf(alloc),
      coverage_buf(alloc),
      bold_row_scratch(alloc),
      end_pts(alloc),
      flags(alloc),
      raw_x(alloc),
      raw_y(alloc),
      pts_x(alloc),
      pts_y(alloc),
      var_delta_x(alloc),
      var_delta_y(alloc),
      tuple_delta_x(alloc),
      tuple_delta_y(alloc),
      var_touched(alloc),
      var_point_indices(alloc),
      shared_point_indices(alloc) {}

void RasterScratch::release() noexcept {
    segments = Array<Segment>(allocator);
    delta_buf = Array<f32>(allocator);
    coverage_buf = Array<f32>(allocator);
    bold_row_scratch = Array<f32>(allocator);
    end_pts = Array<u16>(allocator);
    flags = Array<u8>(allocator);
    raw_x = Array<i32>(allocator);
    raw_y = Array<i32>(allocator);
    pts_x = Array<f32>(allocator);
    pts_y = Array<f32>(allocator);
    var_delta_x = Array<f32>(allocator);
    var_delta_y = Array<f32>(allocator);
    tuple_delta_x = Array<f32>(allocator);
    tuple_delta_y = Array<f32>(allocator);
    var_touched = Array<u8>(allocator);
    var_point_indices = Array<u32>(allocator);
    shared_point_indices = Array<u32>(allocator);
}

// ==============================================================================
// OutlineBuilder — Vector Sink OR Adaptive Bezier Flattening
// ==============================================================================

void FontFace::OutlineBuilder::move_to(keel::f32 x, keel::f32 y) {
    close_contour();
    cur_x = x;
    cur_y = y;
    start_x = x;
    start_y = y;
    has_contour = true;
    if (sink && sink->move_to) {
        sink->move_to(sink->user, x, y);
    }
}

void FontFace::OutlineBuilder::line_to(keel::f32 x, keel::f32 y) {
    if (!has_contour) {
        move_to(x, y);
        return;
    }
    if (x != cur_x || y != cur_y) {
        if (sink && sink->line_to) {
            sink->line_to(sink->user, x, y);
        }
        if (segments) {
            segments->push_back(RasterScratch::Segment{cur_x, cur_y, x, y});
        }
        cur_x = x;
        cur_y = y;
    }
}

void FontFace::OutlineBuilder::quad_to(
    keel::f32 cx,
    keel::f32 cy,
    keel::f32 x,
    keel::f32 y,
    keel::f32 flatness
) {
    if (!has_contour) {
        move_to(x, y);
        return;
    }
    if (sink) {
        if (sink->quad_to) {
            sink->quad_to(sink->user, cx, cy, x, y);
            cur_x = x;
            cur_y = y;
            return;
        }
    }
    const keel::f32 x0 = cur_x;
    const keel::f32 y0 = cur_y;
    const keel::f32 ddx = 0.25f * (x0 - 2.0f * cx + x);
    const keel::f32 ddy = 0.25f * (y0 - 2.0f * cy + y);
    const keel::f32 err = keel::sqrt(ddx * ddx + ddy * ddy);
    const keel::i32 steps = keel::clamp(
        keel::ceil_i32(keel::sqrt(err / keel::max(flatness, 0.02f))),
        1,
        32
    );
    if (steps <= 1) {
        line_to(x, y);
        return;
    }
    const keel::f32 invN = 1.0f / keel::as<keel::f32>(steps);
    for (keel::i32 i = 1; i < steps; ++i) {
        const keel::f32 t = keel::as<keel::f32>(i) * invN;
        const keel::f32 u = 1.0f - t;
        const keel::f32 px = u * u * x0 + 2.0f * u * t * cx + t * t * x;
        const keel::f32 py = u * u * y0 + 2.0f * u * t * cy + t * t * y;
        line_to(px, py);
    }
    line_to(x, y);
}

void FontFace::OutlineBuilder::cubic_to(
    keel::f32 c1x,
    keel::f32 c1y,
    keel::f32 c2x,
    keel::f32 c2y,
    keel::f32 x,
    keel::f32 y,
    keel::f32 flatness
) {
    if (!has_contour) {
        move_to(x, y);
        return;
    }
    if (sink) {
        if (sink->cubic_to) {
            sink->cubic_to(sink->user, c1x, c1y, c2x, c2y, x, y);
            cur_x = x;
            cur_y = y;
            return;
        }
    }
    const keel::f32 x0 = cur_x;
    const keel::f32 y0 = cur_y;
    const keel::f32 ax = x0 - 2.0f * c1x + c2x;
    const keel::f32 ay = y0 - 2.0f * c1y + c2y;
    const keel::f32 bx = c1x - 2.0f * c2x + x;
    const keel::f32 by = c1y - 2.0f * c2y + y;
    const keel::f32 maxD = keel::max(keel::sqrt(ax * ax + ay * ay), keel::sqrt(bx * bx + by * by));
    const keel::i32 steps = keel::clamp(
        keel::ceil_i32(keel::sqrt(0.75f * maxD / keel::max(flatness, 0.02f))),
        1,
        48
    );
    if (steps <= 1) {
        line_to(x, y);
        return;
    }
    const keel::f32 invN = 1.0f / keel::as<keel::f32>(steps);
    for (keel::i32 i = 1; i < steps; ++i) {
        const keel::f32 t = keel::as<keel::f32>(i) * invN;
        const keel::f32 u = 1.0f - t;
        const keel::f32 u2 = u * u;
        const keel::f32 t2 = t * t;
        const keel::f32 px = u2 * u * x0 + 3.0f * u2 * t * c1x + 3.0f * u * t2 * c2x + t2 * t * x;
        const keel::f32 py = u2 * u * y0 + 3.0f * u2 * t * c1y + 3.0f * u * t2 * c2y + t2 * t * y;
        line_to(px, py);
    }
    line_to(x, y);
}

void FontFace::OutlineBuilder::close_contour() {
    if (has_contour) {
        if (segments && (cur_x != start_x || cur_y != start_y)) {
            segments->push_back(RasterScratch::Segment{cur_x, cur_y, start_x, start_y});
            cur_x = start_x;
            cur_y = start_y;
        }
        if (sink && sink->close) {
            sink->close(sink->user);
        }
        has_contour = false;
    }
}

// ==============================================================================
// Vertical Blue-Zone Autohinting + Horizontal Stem Snapping
// ==============================================================================

keel::f32 FontFace::HintParams::map_y(keel::f32 fy) const noexcept {
    if (!enabled || cap_height_units <= 0.0f) {
        return fy * scale;
    }

    const keel::f32 clampU = keel::max(0.0f, overshoot_clamp_units);
    if (fy < 0.0f) {
        if (descender_units < 0.0f) {
            const keel::f32 baseClamp = keel::min(clampU, -0.25f * descender_units);
            if (fy >= -baseClamp) {
                return 0.0f;
            }
            if (fy >= descender_units) {
                const keel::f32 denom = descender_units + baseClamp;
                return (denom < -1.0e-5f) ? ((fy + baseClamp) * (descender_px / denom)) : 0.0f;
            }
            if (fy >= descender_units - clampU) {
                return descender_px;
            }
            return descender_px + (fy - descender_units + clampU) * scale;
        }
        if (fy >= -clampU) {
            return 0.0f;
        }
        return (fy + clampU) * scale;
    }

    if (!use_x_height || x_height_units <= 0.0f || cap_height_units <= x_height_units) {
        if (fy <= cap_height_units) {
            return fy * (cap_height_px / cap_height_units);
        }
        if (fy <= cap_height_units + clampU) {
            return cap_height_px;
        }
        return cap_height_px + (fy - cap_height_units - clampU) * scale;
    }

    if (fy <= x_height_units) {
        return fy * (x_height_px / x_height_units);
    }
    const keel::f32 upperSpanU = cap_height_units - x_height_units;
    const keel::f32 xhClamp = keel::min(clampU, 0.25f * upperSpanU);
    if (fy <= x_height_units + xhClamp) {
        return x_height_px;
    }
    if (fy <= cap_height_units) {
        const keel::f32 denom = keel::max(1.0e-5f, upperSpanU - xhClamp);
        return x_height_px + (fy - x_height_units - xhClamp) * ((cap_height_px - x_height_px) / denom);
    }
    if (fy <= cap_height_units + clampU) {
        return cap_height_px;
    }
    return cap_height_px + (fy - cap_height_units - clampU) * scale;
}

namespace {

struct WarpAnchor {
    keel::f32 src{0.0f};
    keel::f32 dst{0.0f};
    keel::u8 priority{0u}; ///< Higher priority wins when merging near-identical anchors
};

void apply_monotonic_warp(
    keel::Array<keel::f32>& coords,
    keel::SmallArray<WarpAnchor, 24>& anchors
) noexcept {
    if (anchors.empty() || coords.empty()) {
        return;
    }

    // Insertion sort by src ascending
    for (keel::usize i = 1u; i < anchors.size(); ++i) {
        const WarpAnchor key = anchors[i];
        keel::usize j = i;
        while (j > 0u && anchors[j - 1u].src > key.src) {
            anchors[j] = anchors[j - 1u];
            --j;
        }
        anchors[j] = key;
    }

    // Deduplicate near-identical src positions (keep higher priority)
    keel::SmallArray<WarpAnchor, 24> clean;
    for (keel::usize i = 0u; i < anchors.size(); ++i) {
        if (!clean.empty() && keel::abs(anchors[i].src - clean.back().src) < 0.08f) {
            if (anchors[i].priority > clean.back().priority) {
                clean.back() = anchors[i];
            }
            continue;
        }
        clean.push_back(anchors[i]);
    }

    if (clean.empty()) {
        return;
    }

    // Guarantee non-decreasing dst so contours never invert or fold
    for (keel::usize i = 1u; i < clean.size(); ++i) {
        if (clean[i].dst < clean[i - 1u].dst) {
            clean[i].dst = clean[i - 1u].dst;
        }
    }

    const keel::usize n = clean.size();
    for (keel::usize p = 0u; p < coords.size(); ++p) {
        const keel::f32 v = coords[p];
        if (v <= clean[0].src) {
            coords[p] = clean[0].dst + (v - clean[0].src);
        } else if (v >= clean[n - 1u].src) {
            coords[p] = clean[n - 1u].dst + (v - clean[n - 1u].src);
        } else {
            for (keel::usize i = 0u; i + 1u < n; ++i) {
                const keel::f32 s0 = clean[i].src;
                const keel::f32 s1 = clean[i + 1u].src;
                if (v <= s1) {
                    const keel::f32 span = s1 - s0;
                    const keel::f32 t = (span > 1.0e-5f) ? ((v - s0) / span) : 0.0f;
                    coords[p] = clean[i].dst + t * (clean[i + 1u].dst - clean[i].dst);
                    break;
                }
            }
        }
    }
}

[[nodiscard]] bool contours_have_x_height_top_extremum(
    const keel::Array<keel::f32>& ptsX,
    const keel::Array<keel::f32>& ptsY,
    const keel::Array<keel::u16>& endPts,
    keel::f32 xHeightUnits,
    keel::f32 unitsPerEm
) noexcept {
    if (ptsY.empty() || endPts.empty() || xHeightUnits <= 0.0f || unitsPerEm <= 0.0f) {
        return false;
    }
    const keel::u32 numPts = keel::as<keel::u32>(ptsY.size());
    keel::f32 totalArea2 = 0.0f;
    keel::u32 startIdx = 0u;
    for (keel::usize c = 0u; c < endPts.size(); ++c) {
        const keel::u32 endIdx = endPts[c];
        if (endIdx >= numPts || endIdx < startIdx) break;
        const keel::u32 count = endIdx - startIdx + 1u;
        if (count >= 3u) {
            for (keel::u32 i = 0u; i < count; ++i) {
                const keel::u32 a = startIdx + i;
                const keel::u32 b = startIdx + ((i + 1u) % count);
                totalArea2 += ptsX[a] * ptsY[b] - ptsX[b] * ptsY[a];
            }
        }
        startIdx = endIdx + 1u;
    }
    const keel::f32 outerSign = (keel::abs(totalArea2) > 1.0e-3f)
        ? ((totalArea2 < 0.0f) ? -1.0f : 1.0f)
        : 0.0f;

    const keel::f32 tolLo = 0.025f * unitsPerEm;
    const keel::f32 tolHi = 0.035f * unitsPerEm;
    const keel::f32 bandLo = xHeightUnits - tolLo;
    const keel::f32 bandHi = xHeightUnits + tolHi;
    const keel::f32 minCrossbarW = 0.035f * unitsPerEm;

    startIdx = 0u;
    for (keel::usize c = 0u; c < endPts.size(); ++c) {
        const keel::u32 endIdx = endPts[c];
        if (endIdx >= numPts || endIdx < startIdx) break;
        const keel::u32 count = endIdx - startIdx + 1u;
        if (count < 3u) {
            startIdx = endIdx + 1u;
            continue;
        }
        keel::f32 cArea2 = 0.0f;
        keel::f32 cMinY = 1.0e9f;
        keel::f32 cMaxY = -1.0e9f;
        for (keel::u32 i = 0u; i < count; ++i) {
            const keel::u32 a = startIdx + i;
            const keel::u32 b = startIdx + ((i + 1u) % count);
            cArea2 += ptsX[a] * ptsY[b] - ptsX[b] * ptsY[a];
            cMinY = keel::min(cMinY, ptsY[a]);
            cMaxY = keel::max(cMaxY, ptsY[a]);
        }
        if (outerSign != 0.0f && cArea2 * outerSign < 0.0f) {
            startIdx = endIdx + 1u;
            continue; // Skip inner counter holes ('8', '9', '6', 'B', 'P', 'R', 'A')
        }
        if (cMaxY - cMinY <= tolLo) {
            startIdx = endIdx + 1u;
            continue;
        }
        for (keel::u32 i = 0u; i < count; ++i) {
            const keel::u32 a = startIdx + i;
            const keel::f32 py = ptsY[a];
            if (py < bandLo || py > bandHi) continue;

            // Check top-facing horizontal crossbar edge (e.g. 't', 'f')
            const keel::u32 nextIdx = startIdx + ((i + 1u) % count);
            const keel::f32 edgeDx = ptsX[nextIdx] - ptsX[a];
            if (keel::abs(ptsY[nextIdx] - py) <= 1.0f &&
                keel::abs(edgeDx) >= minCrossbarW &&
                (outerSign == 0.0f || edgeDx * (-outerSign) > 0.0f)) {
                return true;
            }

            // Check true local Y-maximum along outer contour (e.g. 'a'..'z', 'b','d','h','p','q' bowls)
            keel::f32 prevDiffY = py;
            for (keel::u32 step = 1u; step < count; ++step) {
                const keel::f32 cand = ptsY[startIdx + ((i + count - step) % count)];
                if (keel::abs(cand - py) > 1.0f) {
                    prevDiffY = cand;
                    break;
                }
            }
            keel::f32 nextDiffY = py;
            for (keel::u32 step = 1u; step < count; ++step) {
                const keel::f32 cand = ptsY[startIdx + ((i + step) % count)];
                if (keel::abs(cand - py) > 1.0f) {
                    nextDiffY = cand;
                    break;
                }
            }
            if (py > prevDiffY && py > nextDiffY) {
                return true;
            }
        }
        startIdx = endIdx + 1u;
    }
    return false;
}

[[nodiscard]] constexpr bool bbox_top_uses_x_height(
    keel::f32 topUnits,
    keel::f32 xHeightUnits,
    keel::f32 capHeightUnits,
    keel::f32 unitsPerEm
) noexcept {
    return !(topUnits > xHeightUnits + 0.035f * unitsPerEm &&
             topUnits <= capHeightUnits + 0.045f * unitsPerEm);
}

} // namespace

void FontFace::apply_horizontal_stem_snapping(
    keel::Array<keel::f32>& ptsX,
    keel::Array<keel::f32>& ptsY,
    const keel::Array<keel::u8>& flags,
    const keel::Array<keel::u16>& endPts,
    const HintParams& hint
) const noexcept {
    if (!hint.enabled || !hint.snap_stems || ptsY.empty()) {
        return;
    }

    const keel::f32 xMul = keel::max(hint.x_mul, 1.0f);
    const keel::f32 minHorizLen = 0.80f * xMul;
    const keel::f32 minOverlap = 0.52f * xMul;

    struct HEdge {
        keel::f32 y{0.0f};
        keel::f32 xMin{0.0f};
        keel::f32 xMax{0.0f};
        keel::i8 dir{0}; ///< +1 if dx > 0, -1 if dx < 0
    };

    keel::SmallArray<HEdge, 32> edges;
    const keel::u32 numPts = keel::as<keel::u32>(ptsY.size());
    keel::u32 startIdx = 0u;

    keel::f32 glyphMinY = 1.0e9f;
    keel::f32 glyphMaxY = -1.0e9f;
    for (keel::u32 i = 0u; i < numPts; ++i) {
        glyphMinY = keel::min(glyphMinY, ptsY[i]);
        glyphMaxY = keel::max(glyphMaxY, ptsY[i]);
    }

    for (keel::usize c = 0u; c < endPts.size(); ++c) {
        const keel::u32 endIdx = endPts[c];
        if (endIdx >= numPts || endIdx < startIdx) break;
        const keel::u32 count = endIdx - startIdx + 1u;
        if (count < 2u) {
            startIdx = endIdx + 1u;
            continue;
        }
        for (keel::u32 i = 0u; i < count; ++i) {
            const keel::u32 a = startIdx + i;
            const keel::u32 b = startIdx + ((i + 1u) % count);
            if ((flags[a] & 0x01u) == 0u || (flags[b] & 0x01u) == 0u) continue;
            const keel::f32 dy = keel::abs(ptsY[b] - ptsY[a]);
            const keel::f32 dx = ptsX[b] - ptsX[a];
            if (dy <= 0.08f && keel::abs(dx) >= minHorizLen) {
                const keel::f32 yAvg = 0.5f * (ptsY[a] + ptsY[b]);
                if (edges.size() < 32u) {
                    edges.push_back(HEdge{
                        .y = yAvg,
                        .xMin = keel::min(ptsX[a], ptsX[b]),
                        .xMax = keel::max(ptsX[a], ptsX[b]),
                        .dir = (dx > 0.0f) ? keel::as<keel::i8>(1) : keel::as<keel::i8>(-1)
                    });
                }
            }
        }
        startIdx = endIdx + 1u;
    }

    if (edges.size() < 2u) {
        return;
    }

    keel::SmallArray<WarpAnchor, 24> anchors;
    keel::StaticArray<keel::u8, 32> paired{};
    bool hasStemSnap = false;

    for (keel::usize i = 0u; i < edges.size(); ++i) {
        if (paired[i] != 0u) continue;
        keel::usize bestJ = edges.size();
        keel::f32 bestDist = 3.5f;
        for (keel::usize j = i + 1u; j < edges.size(); ++j) {
            if (paired[j] != 0u) continue;
            if (edges[i].dir == edges[j].dir) continue;
            const keel::f32 overlap = keel::min(edges[i].xMax, edges[j].xMax) - keel::max(edges[i].xMin, edges[j].xMin);
            if (overlap < minOverlap) continue;
            const keel::f32 dist = keel::abs(edges[i].y - edges[j].y);
            if (dist >= 0.40f && dist < bestDist) {
                bestDist = dist;
                bestJ = j;
            }
        }
        if (bestJ < edges.size()) {
            paired[i] = 1u;
            paired[bestJ] = 1u;
            const keel::f32 yTop = keel::min(edges[i].y, edges[bestJ].y);
            const keel::f32 yBot = keel::max(edges[i].y, edges[bestJ].y);
            if (is_near_int(yTop) && is_near_int(yBot)) {
                if (anchors.size() + 2u <= 20u) {
                    anchors.push_back(WarpAnchor{yTop, keel::round(yTop), 2u});
                    anchors.push_back(WarpAnchor{yBot, keel::round(yBot), 2u});
                }
                continue;
            }
            const keel::f32 thick = yBot - yTop;
            // Only snap very thin horizontal bars (<= 1.15px, small sizes <= ~13px) to 1.0px;
            // at larger / fractional-DPI sizes, align the primary edge cleanly to an integer row
            // while preserving the glyph's natural stroke thickness (no thinned T-bars or 1px<->2px jumps).
            const keel::f32 snappedThick = (thick <= 1.15f) ? 1.0f : thick;
            const keel::f32 mid = 0.5f * (yTop + yBot);
            keel::f32 newTop = keel::round(mid - 0.5f * snappedThick);
            keel::f32 newBot = newTop + snappedThick;
            if (is_near_int(yBot, 0.05f)) {
                newBot = keel::round(yBot);
                newTop = newBot - snappedThick;
            } else if (is_near_int(yTop, 0.05f)) {
                newTop = keel::round(yTop);
                newBot = newTop + snappedThick;
            }
            if (keel::abs(newTop - yTop) <= 0.65f && keel::abs(newBot - yBot) <= 0.65f) {
                if (anchors.size() + 2u <= 20u) {
                    anchors.push_back(WarpAnchor{yTop, newTop, 1u});
                    anchors.push_back(WarpAnchor{yBot, newBot, 1u});
                    hasStemSnap = true;
                }
            }
        }
    }

    if (!hasStemSnap) {
        return;
    }

    // Pin active blue zones inside glyph bounds so monotonic warp preserves baseline/x-height/cap-height
    keel::SmallArray<keel::f32, 4> blueZones;
    blueZones.push_back(-hint.cap_height_px);
    if (hint.use_x_height) {
        blueZones.push_back(-hint.x_height_px);
    }
    blueZones.push_back(0.0f);
    blueZones.push_back(-hint.descender_px);
    for (keel::usize b = 0u; b < blueZones.size(); ++b) {
        const keel::f32 bz = blueZones[b];
        if (bz >= glyphMinY - 0.25f && bz <= glyphMaxY + 0.25f && anchors.size() < 24u) {
            anchors.push_back(WarpAnchor{bz, bz, 3u});
        }
    }

    apply_monotonic_warp(ptsY, anchors);
}

void FontFace::apply_vertical_stem_snapping(
    keel::Array<keel::f32>& ptsX,
    keel::Array<keel::f32>& ptsY,
    const keel::Array<keel::u8>& flags,
    const keel::Array<keel::u16>& endPts,
    const HintParams& hint
) const noexcept {
    if (!hint.enabled || !hint.snap_vertical_stems || ptsX.empty()) {
        return;
    }

    const keel::f32 xMul = keel::max(hint.x_mul, 1.0f);
    const keel::f32 maxDx = 0.08f * xMul;
    const keel::f32 minVertLen = 1.25f;
    const keel::f32 minOverlap = 0.85f;

    struct VEdge {
        keel::f32 x{0.0f};
        keel::f32 yMin{0.0f};
        keel::f32 yMax{0.0f};
        keel::i8 dir{0}; ///< +1 if dy > 0, -1 if dy < 0
    };

    keel::SmallArray<VEdge, 32> edges;
    const keel::u32 numPts = keel::as<keel::u32>(ptsX.size());
    keel::u32 startIdx = 0u;

    for (keel::usize c = 0u; c < endPts.size(); ++c) {
        const keel::u32 endIdx = endPts[c];
        if (endIdx >= numPts || endIdx < startIdx) break;
        const keel::u32 count = endIdx - startIdx + 1u;
        if (count < 2u) {
            startIdx = endIdx + 1u;
            continue;
        }
        for (keel::u32 i = 0u; i < count; ++i) {
            const keel::u32 a = startIdx + i;
            const keel::u32 b = startIdx + ((i + 1u) % count);
            if ((flags[a] & 0x01u) == 0u || (flags[b] & 0x01u) == 0u) continue;
            const keel::f32 dx = keel::abs(ptsX[b] - ptsX[a]);
            const keel::f32 dy = ptsY[b] - ptsY[a];
            if (dx <= maxDx && keel::abs(dy) >= minVertLen) {
                const keel::f32 xAvg = 0.5f * (ptsX[a] + ptsX[b]);
                if (edges.size() < 32u) {
                    edges.push_back(VEdge{
                        .x = xAvg,
                        .yMin = keel::min(ptsY[a], ptsY[b]),
                        .yMax = keel::max(ptsY[a], ptsY[b]),
                        .dir = (dy > 0.0f) ? keel::as<keel::i8>(1) : keel::as<keel::i8>(-1)
                    });
                }
            }
        }
        startIdx = endIdx + 1u;
    }

    if (edges.size() < 2u) {
        return;
    }

    struct VStem {
        keel::f32 xL{0.0f};
        keel::f32 xR{0.0f};
        keel::f32 widthPx{0.0f};
    };

    keel::SmallArray<VStem, 12> stems;
    keel::StaticArray<keel::u8, 32> paired{};

    for (keel::usize i = 0u; i < edges.size(); ++i) {
        if (paired[i] != 0u) continue;
        keel::usize bestJ = edges.size();
        keel::f32 bestDistPx = 3.6f;
        for (keel::usize j = i + 1u; j < edges.size(); ++j) {
            if (paired[j] != 0u) continue;
            if (edges[i].dir == edges[j].dir) continue;
            const keel::f32 overlap = keel::min(edges[i].yMax, edges[j].yMax) - keel::max(edges[i].yMin, edges[j].yMin);
            if (overlap < minOverlap) continue;
            const keel::f32 distPx = keel::abs(edges[i].x - edges[j].x) / xMul;
            if (distPx >= 0.68f && distPx < bestDistPx) {
                bestDistPx = distPx;
                bestJ = j;
            }
        }
        if (bestJ < edges.size() && stems.size() < 12u) {
            paired[i] = 1u;
            paired[bestJ] = 1u;
            const keel::f32 xL = keel::min(edges[i].x, edges[bestJ].x);
            const keel::f32 xR = keel::max(edges[i].x, edges[bestJ].x);
            stems.push_back(VStem{xL, xR, bestDistPx});
        }
    }

    if (stems.empty()) {
        return;
    }

    // Sort stems left-to-right and drop any overlapping stem pairs
    for (keel::usize i = 1u; i < stems.size(); ++i) {
        const VStem key = stems[i];
        keel::usize j = i;
        while (j > 0u && stems[j - 1u].xL > key.xL) {
            stems[j] = stems[j - 1u];
            --j;
        }
        stems[j] = key;
    }

    // Compute unified stem width across all stems in this glyph using a conservative threshold
    // (+0.22px bias) so stems around 1.45-1.65px do not split between 1px lowercase and 2px uppercase.
    keel::f32 sumW = 0.0f;
    for (keel::usize i = 0u; i < stems.size(); ++i) {
        sumW += stems[i].widthPx;
    }
    const keel::f32 avgW = sumW / keel::as<keel::f32>(stems.size());
    const keel::f32 targetStemPx = keel::max(1.0f, keel::floor(avgW + 0.22f));

    keel::SmallArray<WarpAnchor, 24> anchors;
    keel::f32 prevDstR = -1.0e9f;
    for (keel::usize i = 0u; i < stems.size(); ++i) {
        const keel::f32 xL = stems[i].xL;
        const keel::f32 xR = stems[i].xR;
        if (i > 0u && xL < stems[i - 1u].xR - 0.1f * xMul) {
            continue;
        }
        const keel::f32 useWPx = (keel::abs(stems[i].widthPx - avgW) <= 0.35f)
            ? targetStemPx
            : keel::max(1.0f, keel::floor(stems[i].widthPx + 0.22f));
        const keel::f32 midPx = 0.5f * (xL + xR) / xMul;
        keel::f32 newLPx = keel::round(midPx - 0.5f * useWPx);
        keel::f32 newRPx = newLPx + useWPx;

        // Preserve at least 1px counter gap between adjacent vertical stems (e.g. 'm', 'n', 'H')
        if (prevDstR > -1.0e8f && newLPx < prevDstR + 1.0f) {
            newLPx = prevDstR + 1.0f;
            newRPx = newLPx + useWPx;
        }

        const keel::f32 newL = newLPx * xMul;
        const keel::f32 newR = newRPx * xMul;
        if (keel::abs(newLPx - xL / xMul) <= 0.85f && keel::abs(newRPx - xR / xMul) <= 0.85f) {
            if (anchors.size() + 2u <= 24u) {
                anchors.push_back(WarpAnchor{xL, newL, 1u});
                anchors.push_back(WarpAnchor{xR, newR, 1u});
                prevDstR = newRPx;
            }
        }
    }

    if (!anchors.empty()) {
        apply_monotonic_warp(ptsX, anchors);
    }
}

// ==============================================================================
// Bounds-Checked Big-Endian Readers
// ==============================================================================

bool FontFace::read_u8(usize off, u8& out) const noexcept {
    if (off >= m_data.size()) return false;
    out = m_data[off];
    return true;
}

bool FontFace::read_u16(usize off, u16& out) const noexcept {
    if (off + 2u > m_data.size()) return false;
    out = as<u16>((as<u32>(m_data[off]) << 8u) | as<u32>(m_data[off + 1u]));
    return true;
}

bool FontFace::read_i16(usize off, i16& out) const noexcept {
    u16 u = 0u;
    if (!read_u16(off, u)) return false;
    out = as<i16>(u);
    return true;
}

bool FontFace::read_u32(usize off, u32& out) const noexcept {
    if (off + 4u > m_data.size()) return false;
    out = (as<u32>(m_data[off]) << 24u) |
          (as<u32>(m_data[off + 1u]) << 16u) |
          (as<u32>(m_data[off + 2u]) << 8u) |
          as<u32>(m_data[off + 3u]);
    return true;
}

bool FontFace::read_i32(usize off, i32& out) const noexcept {
    u32 u = 0u;
    if (!read_u32(off, u)) return false;
    out = as<i32>(u);
    return true;
}

// ==============================================================================
// SFNT Loading (TTF / TTC Multi-Face / OTF) & Metadata (`name`, `OS/2`, `post`)
// ==============================================================================

FontFace::FontFace() noexcept : FontFace(nullptr) {}

FontFace::FontFace(Allocator* alloc) noexcept
    : m_alloc(alloc),
      m_owned_data(alloc),
      m_gpos_kern_lookups(alloc),
      m_axes(alloc),
      m_user_coords(alloc),
      m_norm_coords(alloc),
      m_named_instances(alloc),
      m_avar_maps(alloc),
      m_cff_fd_array(alloc) {}

void FontFace::reset_moved_from() noexcept {
    m_data = {};
    m_valid = false;
    m_is_cff = false;
    m_units_per_em = 1000u;
    m_num_glyphs = 0u;
    m_num_h_metrics = 0u;
    m_index_to_loc_format = 0;
    m_ascender = 800;
    m_descender = -200;
    m_line_gap = 0;
    m_cap_height = 700;
    m_x_height = 500;
    m_descender_blue = -200;
    m_underline_pos = -100;
    m_underline_thickness = 50;
    m_strikeout_pos = 260;
    m_strikeout_size = 50;
    m_weight_class = 400u;
    m_is_italic = false;
    m_is_monospace = false;
    m_family_name.clear();
    m_subfamily_name.clear();
    m_ascii_glyphs = {};
    m_hmtx_offset = 0u;
    m_loca_offset = 0u;
    m_loca_length = 0u;
    m_glyf_offset = 0u;
    m_glyf_length = 0u;
    m_kern_offset = 0u;
    m_kern_length = 0u;
    m_cmap_subtable_offset = 0u;
    m_cmap_format = 0u;
    m_axes.clear();
    m_user_coords.clear();
    m_norm_coords.clear();
    m_has_active_variation = false;
    m_gvar_offset = 0u;
    m_gvar_length = 0u;
    m_gvar_axis_count = 0u;
    m_gvar_shared_tuple_count = 0u;
    m_gvar_shared_tuples_offset = 0u;
    m_gvar_glyph_count = 0u;
    m_gvar_flags = 0u;
    m_gvar_data_array_offset = 0u;
    m_hvar_offset = 0u;
    m_hvar_ivs_offset = 0u;
    m_hvar_adv_map_offset = 0u;
    m_cff_offset = 0u;
    m_cff_length = 0u;
    m_cff_char_strings = {};
    m_cff_global_subrs = {};
    m_cff_default_fd = {};
    m_cff_fd_select_offset = 0u;
}

FontFace::FontFace(FontFace&& other) noexcept
    : m_alloc(other.m_alloc),
      m_owned_data(keel::move(other.m_owned_data)),
      m_data(other.m_data),
      m_valid(other.m_valid),
      m_is_cff(other.m_is_cff),
      m_units_per_em(other.m_units_per_em),
      m_num_glyphs(other.m_num_glyphs),
      m_num_h_metrics(other.m_num_h_metrics),
      m_index_to_loc_format(other.m_index_to_loc_format),
      m_ascender(other.m_ascender),
      m_descender(other.m_descender),
      m_line_gap(other.m_line_gap),
      m_cap_height(other.m_cap_height),
      m_x_height(other.m_x_height),
      m_descender_blue(other.m_descender_blue),
      m_underline_pos(other.m_underline_pos),
      m_underline_thickness(other.m_underline_thickness),
      m_strikeout_pos(other.m_strikeout_pos),
      m_strikeout_size(other.m_strikeout_size),
      m_weight_class(other.m_weight_class),
      m_is_italic(other.m_is_italic),
      m_is_monospace(other.m_is_monospace),
      m_family_name(keel::move(other.m_family_name)),
      m_subfamily_name(keel::move(other.m_subfamily_name)),
      m_ascii_glyphs(other.m_ascii_glyphs),
      m_hmtx_offset(other.m_hmtx_offset),
      m_loca_offset(other.m_loca_offset),
      m_loca_length(other.m_loca_length),
      m_glyf_offset(other.m_glyf_offset),
      m_glyf_length(other.m_glyf_length),
      m_kern_offset(other.m_kern_offset),
      m_kern_length(other.m_kern_length),
      m_cmap_subtable_offset(other.m_cmap_subtable_offset),
      m_cmap_format(other.m_cmap_format),
      m_gpos_kern_lookups(keel::move(other.m_gpos_kern_lookups)),
      m_axes(keel::move(other.m_axes)),
      m_user_coords(keel::move(other.m_user_coords)),
      m_norm_coords(keel::move(other.m_norm_coords)),
      m_named_instances(keel::move(other.m_named_instances)),
      m_avar_maps(keel::move(other.m_avar_maps)),
      m_has_active_variation(other.m_has_active_variation),
      m_gvar_offset(other.m_gvar_offset),
      m_gvar_length(other.m_gvar_length),
      m_gvar_axis_count(other.m_gvar_axis_count),
      m_gvar_shared_tuple_count(other.m_gvar_shared_tuple_count),
      m_gvar_shared_tuples_offset(other.m_gvar_shared_tuples_offset),
      m_gvar_glyph_count(other.m_gvar_glyph_count),
      m_gvar_flags(other.m_gvar_flags),
      m_gvar_data_array_offset(other.m_gvar_data_array_offset),
      m_hvar_offset(other.m_hvar_offset),
      m_hvar_ivs_offset(other.m_hvar_ivs_offset),
      m_hvar_adv_map_offset(other.m_hvar_adv_map_offset),
      m_cff_offset(other.m_cff_offset),
      m_cff_length(other.m_cff_length),
      m_cff_char_strings(other.m_cff_char_strings),
      m_cff_global_subrs(other.m_cff_global_subrs),
      m_cff_default_fd(other.m_cff_default_fd),
      m_cff_fd_array(keel::move(other.m_cff_fd_array)),
      m_cff_fd_select_offset(other.m_cff_fd_select_offset) {
    if (!m_owned_data.empty()) {
        m_data = m_owned_data.as_ref();
    }
    other.reset_moved_from();
}

FontFace& FontFace::operator=(FontFace&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    m_alloc = other.m_alloc;
    m_owned_data = keel::move(other.m_owned_data);
    m_data = !m_owned_data.empty() ? m_owned_data.as_ref() : other.m_data;
    m_valid = other.m_valid;
    m_is_cff = other.m_is_cff;
    m_units_per_em = other.m_units_per_em;
    m_num_glyphs = other.m_num_glyphs;
    m_num_h_metrics = other.m_num_h_metrics;
    m_index_to_loc_format = other.m_index_to_loc_format;
    m_ascender = other.m_ascender;
    m_descender = other.m_descender;
    m_line_gap = other.m_line_gap;
    m_cap_height = other.m_cap_height;
    m_x_height = other.m_x_height;
    m_descender_blue = other.m_descender_blue;
    m_underline_pos = other.m_underline_pos;
    m_underline_thickness = other.m_underline_thickness;
    m_strikeout_pos = other.m_strikeout_pos;
    m_strikeout_size = other.m_strikeout_size;
    m_weight_class = other.m_weight_class;
    m_is_italic = other.m_is_italic;
    m_is_monospace = other.m_is_monospace;
    m_family_name = keel::move(other.m_family_name);
    m_subfamily_name = keel::move(other.m_subfamily_name);
    m_ascii_glyphs = other.m_ascii_glyphs;
    m_hmtx_offset = other.m_hmtx_offset;
    m_loca_offset = other.m_loca_offset;
    m_loca_length = other.m_loca_length;
    m_glyf_offset = other.m_glyf_offset;
    m_glyf_length = other.m_glyf_length;
    m_kern_offset = other.m_kern_offset;
    m_kern_length = other.m_kern_length;
    m_cmap_subtable_offset = other.m_cmap_subtable_offset;
    m_cmap_format = other.m_cmap_format;
    m_gpos_kern_lookups = keel::move(other.m_gpos_kern_lookups);
    m_axes = keel::move(other.m_axes);
    m_user_coords = keel::move(other.m_user_coords);
    m_norm_coords = keel::move(other.m_norm_coords);
    m_named_instances = keel::move(other.m_named_instances);
    m_avar_maps = keel::move(other.m_avar_maps);
    m_has_active_variation = other.m_has_active_variation;
    m_gvar_offset = other.m_gvar_offset;
    m_gvar_length = other.m_gvar_length;
    m_gvar_axis_count = other.m_gvar_axis_count;
    m_gvar_shared_tuple_count = other.m_gvar_shared_tuple_count;
    m_gvar_shared_tuples_offset = other.m_gvar_shared_tuples_offset;
    m_gvar_glyph_count = other.m_gvar_glyph_count;
    m_gvar_flags = other.m_gvar_flags;
    m_gvar_data_array_offset = other.m_gvar_data_array_offset;
    m_hvar_offset = other.m_hvar_offset;
    m_hvar_ivs_offset = other.m_hvar_ivs_offset;
    m_hvar_adv_map_offset = other.m_hvar_adv_map_offset;
    m_cff_offset = other.m_cff_offset;
    m_cff_length = other.m_cff_length;
    m_cff_char_strings = other.m_cff_char_strings;
    m_cff_global_subrs = other.m_cff_global_subrs;
    m_cff_default_fd = other.m_cff_default_fd;
    m_cff_fd_array = keel::move(other.m_cff_fd_array);
    m_cff_fd_select_offset = other.m_cff_fd_select_offset;
    other.reset_moved_from();
    return *this;
}

Result<FontFace> FontFace::from_bytes(ByteRef data, u32 face_index, Allocator* alloc) {
    FontFace face(alloc);
    KEEL_TRY(face.load(data, face_index, alloc));
    return face;
}

Result<FontFace> FontFace::from_owned(Array<u8> bytes, u32 face_index, Allocator* alloc) {
    FontFace face(alloc);
    KEEL_TRY(face.load_owned(keel::move(bytes), face_index, alloc));
    return face;
}

Result<FontFace> FontFace::from_file(StringRef path, u32 face_index, Allocator* alloc) {
    KEEL_TRY_ASSIGN(Array<u8> bytes, fs_read_file(path, alloc));
    return from_owned(keel::move(bytes), face_index, alloc);
}

Error FontFace::load_owned(Array<u8> bytes, u32 face_index, Allocator* alloc) {
    Error err = load(bytes.as_ref(), face_index, alloc);
    if (err.is_err()) {
        return err;
    }
    m_owned_data = keel::move(bytes);
    m_data = m_owned_data.as_ref();
    return Error::ok();
}

u32 FontFace::face_count(ByteRef data) noexcept {
    if (data.size() < 12u) return 0u;
    const u32 magic =
        (as<u32>(data[0]) << 24u) |
        (as<u32>(data[1]) << 16u) |
        (as<u32>(data[2]) << 8u) |
        as<u32>(data[3]);
    if (magic == make_tag('t', 't', 'c', 'f')) {
        const u32 numFonts =
            (as<u32>(data[8]) << 24u) |
            (as<u32>(data[9]) << 16u) |
            (as<u32>(data[10]) << 8u) |
            as<u32>(data[11]);
        return numFonts;
    }
    if (magic == 0x00010000u || magic == make_tag('t', 'r', 'u', 'e') || magic == make_tag('O', 'T', 'T', 'O')) {
        return 1u;
    }
    return 0u;
}

Error FontFace::load(ByteRef data, u32 face_index, Allocator* alloc) {
    Allocator* use_alloc = alloc ? alloc : m_alloc;
    Array<u8> prev_owned = keel::move(m_owned_data);
    const bool aliases_owned = !prev_owned.empty() && data.data() != nullptr &&
                               data.data() >= prev_owned.data() &&
                               data.data() <= prev_owned.data() + prev_owned.size();
    *this = FontFace(use_alloc);
    Error err = parse_sfnt(data, face_index);
    if (err.is_err()) {
        *this = FontFace(use_alloc);
        return err;
    }
    if (aliases_owned) {
        m_owned_data = keel::move(prev_owned);
    }
    return Error::ok();
}

Error FontFace::parse_sfnt(ByteRef data, u32 face_index) {
    if (data.size() < 12u) {
        return Error{ErrorCode::InvalidArgument, 0};
    }
    m_data = data;

    u32 sfntOffset = 0u;
    u32 magic = 0u;
    if (!read_u32(0u, magic)) {
        return Error{ErrorCode::InvalidData};
    }

    if (magic == make_tag('t', 't', 'c', 'f')) {
        u32 numFonts = 0u;
        if (!read_u32(8u, numFonts)) {
            return Error{ErrorCode::InvalidData};
        }
        if (face_index >= numFonts) {
            return Error{ErrorCode::OutOfRange, 0};
        }
        if (!read_u32(12u + as<usize>(face_index) * 4u, sfntOffset)) {
            return Error{ErrorCode::InvalidData};
        }
        if (!read_u32(sfntOffset, magic)) {
            return Error{ErrorCode::InvalidData};
        }
    } else if (face_index != 0u) {
        return Error{ErrorCode::OutOfRange, 0};
    }

    const bool isTtf = (magic == 0x00010000u || magic == make_tag('t', 'r', 'u', 'e'));
    const bool isOtf = (magic == make_tag('O', 'T', 'T', 'O'));
    if (!isTtf && !isOtf) {
        return Error{ErrorCode::InvalidData};
    }

    u16 numTables = 0u;
    if (!read_u16(as<usize>(sfntOffset) + 4u, numTables) || numTables == 0u) {
        return Error{ErrorCode::InvalidData};
    }

    TableRecord headTbl{}, maxpTbl{}, hheaTbl{}, hmtxTbl{}, cmapTbl{};
    TableRecord locaTbl{}, glyfTbl{}, cffTbl{}, os2Tbl{}, postTbl{}, nameTbl{};
    TableRecord kernTbl{}, gposTbl{}, fvarTbl{}, avarTbl{}, gvarTbl{}, hvarTbl{};

    const usize dirStart = as<usize>(sfntOffset) + 12u;
    for (u16 i = 0u; i < numTables; ++i) {
        const usize recOff = dirStart + as<usize>(i) * 16u;
        u32 tag = 0u, off = 0u, len = 0u;
        if (!read_u32(recOff, tag) || !read_u32(recOff + 8u, off) || !read_u32(recOff + 12u, len)) {
            return Error{ErrorCode::InvalidData};
        }
        if (as<usize>(off) + as<usize>(len) > m_data.size()) {
            continue;
        }
        const TableRecord rec{off, len};
        if (tag == make_tag('h', 'e', 'a', 'd')) headTbl = rec;
        else if (tag == make_tag('m', 'a', 'x', 'p')) maxpTbl = rec;
        else if (tag == make_tag('h', 'h', 'e', 'a')) hheaTbl = rec;
        else if (tag == make_tag('h', 'm', 't', 'x')) hmtxTbl = rec;
        else if (tag == make_tag('c', 'm', 'a', 'p')) cmapTbl = rec;
        else if (tag == make_tag('l', 'o', 'c', 'a')) locaTbl = rec;
        else if (tag == make_tag('g', 'l', 'y', 'f')) glyfTbl = rec;
        else if (tag == make_tag('C', 'F', 'F', ' ')) cffTbl = rec;
        else if (tag == make_tag('O', 'S', '/', '2')) os2Tbl = rec;
        else if (tag == make_tag('p', 'o', 's', 't')) postTbl = rec;
        else if (tag == make_tag('n', 'a', 'm', 'e')) nameTbl = rec;
        else if (tag == make_tag('k', 'e', 'r', 'n')) kernTbl = rec;
        else if (tag == make_tag('G', 'P', 'O', 'S')) gposTbl = rec;
        else if (tag == make_tag('f', 'v', 'a', 'r')) fvarTbl = rec;
        else if (tag == make_tag('a', 'v', 'a', 'r')) avarTbl = rec;
        else if (tag == make_tag('g', 'v', 'a', 'r')) gvarTbl = rec;
        else if (tag == make_tag('H', 'V', 'A', 'R')) hvarTbl = rec;
    }

    if (headTbl.length < 54u || maxpTbl.length < 6u || hheaTbl.length < 36u || hmtxTbl.length < 4u || cmapTbl.length < 4u) {
        return Error{ErrorCode::InvalidData};
    }

    if (!read_u16(as<usize>(headTbl.offset) + 18u, m_units_per_em) || m_units_per_em == 0u) {
        return Error{ErrorCode::InvalidData};
    }
    u16 macStyle = 0u;
    (void)read_u16(as<usize>(headTbl.offset) + 44u, macStyle);
    m_is_italic = (macStyle & 0x0002u) != 0u;
    if (!read_i16(as<usize>(headTbl.offset) + 50u, m_index_to_loc_format)) {
        return Error{ErrorCode::InvalidData};
    }
    if (!read_u16(as<usize>(maxpTbl.offset) + 4u, m_num_glyphs) || m_num_glyphs == 0u) {
        return Error{ErrorCode::InvalidData};
    }
    if (!read_i16(as<usize>(hheaTbl.offset) + 4u, m_ascender) ||
        !read_i16(as<usize>(hheaTbl.offset) + 6u, m_descender) ||
        !read_i16(as<usize>(hheaTbl.offset) + 8u, m_line_gap) ||
        !read_u16(as<usize>(hheaTbl.offset) + 34u, m_num_h_metrics) ||
        m_num_h_metrics == 0u) {
        return Error{ErrorCode::InvalidData};
    }

    m_hmtx_offset = hmtxTbl.offset;

    // Optional `OS/2` metadata
    m_x_height = 0;
    m_cap_height = 0;
    if (os2Tbl.length >= 64u) {
        u16 os2Version = 0u;
        (void)read_u16(os2Tbl.offset, os2Version);
        (void)read_u16(as<usize>(os2Tbl.offset) + 4u, m_weight_class);
        (void)read_i16(as<usize>(os2Tbl.offset) + 26u, m_strikeout_size);
        (void)read_i16(as<usize>(os2Tbl.offset) + 28u, m_strikeout_pos);
        u16 fsSel = 0u;
        if (read_u16(as<usize>(os2Tbl.offset) + 62u, fsSel)) {
            if ((fsSel & 0x0001u) != 0u) m_is_italic = true;
        }
        if (os2Version >= 2u && os2Tbl.length >= 90u) {
            (void)read_i16(as<usize>(os2Tbl.offset) + 86u, m_x_height);
            (void)read_i16(as<usize>(os2Tbl.offset) + 88u, m_cap_height);
        }
    }

    // Optional `post` metadata (underline metrics & monospace flag)
    if (postTbl.length >= 16u) {
        (void)read_i16(as<usize>(postTbl.offset) + 8u, m_underline_pos);
        (void)read_i16(as<usize>(postTbl.offset) + 10u, m_underline_thickness);
        u32 fixedPitch = 0u;
        if (read_u32(as<usize>(postTbl.offset) + 12u, fixedPitch)) {
            m_is_monospace = (fixedPitch != 0u);
        }
    }

    if (nameTbl.length >= 6u) {
        (void)parse_name(nameTbl.offset, nameTbl.length);
    }

    if (!parse_cmap(cmapTbl.offset, cmapTbl.length)) {
        return Error{ErrorCode::InvalidData};
    }

    if (cffTbl.length > 0u && (isOtf || glyfTbl.length == 0u)) {
        if (!parse_cff(cffTbl.offset, cffTbl.length)) {
            return Error{ErrorCode::InvalidData};
        }
        m_is_cff = true;
    } else if (locaTbl.length > 0u && glyfTbl.length > 0u) {
        m_loca_offset = locaTbl.offset;
        m_loca_length = locaTbl.length;
        m_glyf_offset = glyfTbl.offset;
        m_glyf_length = glyfTbl.length;
        m_is_cff = false;
    } else {
        return Error{ErrorCode::InvalidData};
    }

    if (kernTbl.length >= 4u) {
        m_kern_offset = kernTbl.offset;
        m_kern_length = kernTbl.length;
    }
    if (gposTbl.length >= 10u) {
        (void)parse_gpos(gposTbl.offset, gposTbl.length);
    }

    // Optional TrueType Variable Font tables (`fvar`, `avar`, `gvar`, `HVAR`)
    if (fvarTbl.length >= 16u && parse_fvar(fvarTbl.offset, fvarTbl.length)) {
        if (avarTbl.length >= 8u) {
            (void)parse_avar(avarTbl.offset, avarTbl.length);
        }
        if (gvarTbl.length >= 20u) {
            (void)parse_gvar(gvarTbl.offset, gvarTbl.length);
        }
        if (hvarTbl.length >= 20u) {
            (void)parse_hvar(hvarTbl.offset, hvarTbl.length);
        }
    }

    m_valid = true;

    // Populate O(1) ASCII glyph lookup cache
    for (u32 cp = 0u; cp < 128u; ++cp) {
        m_ascii_glyphs[cp] = lookup_cmap_uncached(cp);
    }

    // Resolve blue-zone reference heights ('x', 'H', 'p')
    if (m_x_height <= 0) {
        i16 yMin = 0, yMax = 0;
        const u32 gx = glyph_index(as<u32>('x'));
        if (gx != 0u) {
            compute_glyph_units_bbox(gx, yMin, yMax);
            if (yMax > 0) m_x_height = yMax;
        }
    }
    if (m_cap_height <= 0) {
        i16 yMin = 0, yMax = 0;
        const u32 gH = glyph_index(as<u32>('H'));
        if (gH != 0u) {
            compute_glyph_units_bbox(gH, yMin, yMax);
            if (yMax > 0) m_cap_height = yMax;
        }
    }
    {
        i16 yMin = 0, yMax = 0;
        const u32 gp = glyph_index(as<u32>('p'));
        if (gp != 0u) {
            compute_glyph_units_bbox(gp, yMin, yMax);
            m_descender_blue = (yMin < 0) ? yMin : m_descender;
        } else {
            m_descender_blue = m_descender;
        }
    }
    if (m_cap_height <= 0) {
        m_cap_height = as<i16>(round_i32(as<f32>(m_units_per_em) * 0.72f));
    }
    if (m_x_height <= 0 || m_x_height >= m_cap_height) {
        m_x_height = as<i16>(round_i32(as<f32>(m_cap_height) * 0.72f));
    }

    return Error::ok();
}

bool FontFace::parse_name(u32 offset, u32 length) noexcept {
    if (length < 6u) return false;
    u16 count = 0u, strOff = 0u;
    if (!read_u16(as<usize>(offset) + 2u, count) ||
        !read_u16(as<usize>(offset) + 4u, strOff)) {
        return false;
    }
    const usize storageBase = as<usize>(offset) + strOff;

    i32 bestFamRank = -1;
    i32 bestSubRank = -1;

    auto decodeRecord = [&](u16 platId, u16 recOff, u16 recLen, SmallString<64>& out) {
        out.clear();
        const usize start = storageBase + recOff;
        if (start + recLen > m_data.size()) return;
        if (platId == 3u || platId == 0u) {
            for (u32 i = 0u; i + 1u < recLen; i += 2u) {
                u16 cu = 0u;
                if (!read_u16(start + i, cu)) break;
                append_utf8(out, cu);
            }
        } else if (platId == 1u) {
            for (u32 i = 0u; i < recLen; ++i) {
                u8 ch = 0u;
                if (!read_u8(start + i, ch)) break;
                if (ch >= 0x20u && ch < 0x7Fu) {
                    append_utf8(out, ch);
                }
            }
        }
    };

    for (u16 i = 0u; i < count; ++i) {
        const usize r = as<usize>(offset) + 6u + as<usize>(i) * 12u;
        u16 platId = 0u, encId = 0u, langId = 0u, nameId = 0u, recLen = 0u, recOff = 0u;
        if (!read_u16(r, platId) || !read_u16(r + 2u, encId) || !read_u16(r + 4u, langId) ||
            !read_u16(r + 6u, nameId) || !read_u16(r + 8u, recLen) || !read_u16(r + 10u, recOff)) {
            break;
        }
        if (recLen == 0u) continue;
        if (nameId != 1u && nameId != 2u && nameId != 16u && nameId != 17u) continue;

        i32 rank = 0;
        if (platId == 3u && encId == 1u && langId == 0x0409u) rank = 100;
        else if (platId == 3u && encId == 1u) rank = 80;
        else if (platId == 0u) rank = 70;
        else if (platId == 1u && encId == 0u && langId == 0u) rank = 50;
        else continue;

        if (nameId == 16u || nameId == 17u) rank += 20;

        if ((nameId == 1u || nameId == 16u) && rank > bestFamRank) {
            bestFamRank = rank;
            decodeRecord(platId, recOff, recLen, m_family_name);
        } else if ((nameId == 2u || nameId == 17u) && rank > bestSubRank) {
            bestSubRank = rank;
            decodeRecord(platId, recOff, recLen, m_subfamily_name);
        }
    }
    return true;
}

// ==============================================================================
// Unicode cmap Parsing & Lookup (Format 12, 4, 6, 0) + O(1) ASCII LUT
// ==============================================================================

bool FontFace::parse_cmap(u32 offset, u32 length) noexcept {
    if (length < 4u) return false;
    u16 numRecords = 0u;
    if (!read_u16(as<usize>(offset) + 2u, numRecords)) return false;

    i32 bestRank = -1;
    u32 bestSubOff = 0u;
    u16 bestFmt = 0u;

    for (u16 i = 0u; i < numRecords; ++i) {
        const usize recOff = as<usize>(offset) + 4u + as<usize>(i) * 8u;
        u16 platId = 0u, encId = 0u;
        u32 subRel = 0u;
        if (!read_u16(recOff, platId) || !read_u16(recOff + 2u, encId) || !read_u32(recOff + 4u, subRel)) {
            break;
        }
        const usize subAbs = as<usize>(offset) + as<usize>(subRel);
        u16 fmt = 0u;
        if (!read_u16(subAbs, fmt)) continue;
        if (fmt != 12u && fmt != 4u && fmt != 6u && fmt != 0u) continue;

        i32 rank = 0;
        if (fmt == 12u && ((platId == 3u && encId == 10u) || (platId == 0u && (encId == 4u || encId == 6u)))) {
            rank = 100;
        } else if (fmt == 4u && ((platId == 3u && encId == 1u) || (platId == 0u && encId == 3u))) {
            rank = 80;
        } else if (fmt == 12u) {
            rank = 70;
        } else if (fmt == 4u && (platId == 0u || platId == 3u)) {
            rank = 60;
        } else if (fmt == 6u && (platId == 0u || platId == 3u)) {
            rank = 30;
        } else if (fmt == 0u) {
            rank = 10;
        }

        if (rank > bestRank) {
            bestRank = rank;
            bestSubOff = as<u32>(subAbs);
            bestFmt = fmt;
        }
    }

    if (bestRank < 0) {
        return false;
    }
    m_cmap_subtable_offset = bestSubOff;
    m_cmap_format = bestFmt;
    return true;
}

u32 FontFace::glyph_index(u32 codepoint) const noexcept {
    if (!m_valid) return 0u;
    if (codepoint < 128u) {
        return m_ascii_glyphs[codepoint];
    }
    return lookup_cmap_uncached(codepoint);
}

u32 FontFace::lookup_cmap_uncached(u32 codepoint) const noexcept {
    if (m_cmap_subtable_offset == 0u) {
        return 0u;
    }

    const usize sub = as<usize>(m_cmap_subtable_offset);

    if (m_cmap_format == 12u) {
        u32 numGroups = 0u;
        if (!read_u32(sub + 12u, numGroups) || numGroups == 0u) return 0u;
        u32 lo = 0u;
        u32 hi = numGroups;
        while (lo < hi) {
            const u32 mid = lo + ((hi - lo) >> 1u);
            const usize gOff = sub + 16u + as<usize>(mid) * 12u;
            u32 startCp = 0u, endCp = 0u, startGid = 0u;
            if (!read_u32(gOff, startCp) || !read_u32(gOff + 4u, endCp) || !read_u32(gOff + 8u, startGid)) {
                return 0u;
            }
            if (codepoint < startCp) {
                hi = mid;
            } else if (codepoint > endCp) {
                lo = mid + 1u;
            } else {
                const u32 gid = startGid + (codepoint - startCp);
                return (gid < m_num_glyphs) ? gid : 0u;
            }
        }
        return 0u;
    }

    if (m_cmap_format == 4u) {
        if (codepoint > 0xFFFFu) return 0u;
        u16 segCountX2 = 0u;
        if (!read_u16(sub + 6u, segCountX2) || segCountX2 < 2u) return 0u;
        const u32 segCount = as<u32>(segCountX2) >> 1u;
        const usize endCodesOff = sub + 14u;
        const usize startCodesOff = endCodesOff + segCountX2 + 2u;
        const usize idDeltaOff = startCodesOff + segCountX2;
        const usize idRangeOff = idDeltaOff + segCountX2;

        u32 lo = 0u;
        u32 hi = segCount;
        while (lo < hi) {
            const u32 mid = lo + ((hi - lo) >> 1u);
            u16 endC = 0u;
            if (!read_u16(endCodesOff + as<usize>(mid) * 2u, endC)) return 0u;
            if (codepoint > endC) {
                lo = mid + 1u;
            } else {
                hi = mid;
            }
        }
        if (lo >= segCount) return 0u;

        u16 startC = 0u, endC = 0u, rangeOff = 0u;
        i16 delta = 0;
        const usize idx2 = as<usize>(lo) * 2u;
        if (!read_u16(startCodesOff + idx2, startC) ||
            !read_u16(endCodesOff + idx2, endC) ||
            !read_i16(idDeltaOff + idx2, delta) ||
            !read_u16(idRangeOff + idx2, rangeOff)) {
            return 0u;
        }
        if (codepoint < startC || codepoint > endC) return 0u;

        u32 gid = 0u;
        if (rangeOff == 0u) {
            gid = as<u16>(as<i32>(codepoint) + as<i32>(delta));
        } else {
            const usize glyphIdAddr = idRangeOff + idx2 + as<usize>(rangeOff) +
                                      as<usize>(codepoint - startC) * 2u;
            u16 rawGid = 0u;
            if (!read_u16(glyphIdAddr, rawGid) || rawGid == 0u) return 0u;
            gid = as<u16>(as<i32>(rawGid) + as<i32>(delta));
        }
        return (gid < m_num_glyphs) ? gid : 0u;
    }

    if (m_cmap_format == 6u) {
        if (codepoint > 0xFFFFu) return 0u;
        u16 firstCode = 0u, entryCount = 0u;
        if (!read_u16(sub + 6u, firstCode) || !read_u16(sub + 8u, entryCount)) return 0u;
        if (codepoint < firstCode || codepoint >= as<u32>(firstCode) + as<u32>(entryCount)) {
            return 0u;
        }
        u16 gid = 0u;
        if (!read_u16(sub + 10u + as<usize>(codepoint - firstCode) * 2u, gid)) return 0u;
        return (gid < m_num_glyphs) ? gid : 0u;
    }

    if (m_cmap_format == 0u) {
        if (codepoint >= 256u) return 0u;
        u8 gid = 0u;
        if (!read_u8(sub + 6u + codepoint, gid)) return 0u;
        return (gid < m_num_glyphs) ? gid : 0u;
    }

    return 0u;
}

// ==============================================================================
// Variable Fonts (`fvar`, `avar`, `gvar` with IUP, `HVAR`)
// ==============================================================================

bool FontFace::parse_fvar(u32 offset, u32 length) {
    if (length < 16u) return false;
    u16 major = 0u, axesOff = 0u, axisCount = 0u, axisSize = 0u, instCount = 0u, instSize = 0u;
    if (!read_u16(offset, major) || major != 1u ||
        !read_u16(as<usize>(offset) + 4u, axesOff) ||
        !read_u16(as<usize>(offset) + 8u, axisCount) ||
        !read_u16(as<usize>(offset) + 10u, axisSize) ||
        !read_u16(as<usize>(offset) + 12u, instCount) ||
        !read_u16(as<usize>(offset) + 14u, instSize)) {
        return false;
    }
    if (axisCount == 0u || axisCount > 64u || axisSize < 20u) {
        return false;
    }

    m_axes.clear();
    m_user_coords.clear();
    m_norm_coords.clear();
    m_named_instances.clear();

    const usize axesBase = as<usize>(offset) + axesOff;
    for (u16 i = 0u; i < axisCount; ++i) {
        const usize rec = axesBase + as<usize>(i) * axisSize;
        u32 tag = 0u;
        i32 minFx = 0, defFx = 0, maxFx = 0;
        u16 flags = 0u, nameId = 0u;
        if (!read_u32(rec, tag) || !read_i32(rec + 4u, minFx) || !read_i32(rec + 8u, defFx) ||
            !read_i32(rec + 12u, maxFx) || !read_u16(rec + 16u, flags) || !read_u16(rec + 18u, nameId)) {
            m_axes.clear();
            m_user_coords.clear();
            m_norm_coords.clear();
            return false;
        }
        VariationAxis ax{};
        ax.tag = tag;
        ax.min_value = as<f32>(minFx) / 65536.0f;
        ax.default_value = as<f32>(defFx) / 65536.0f;
        ax.max_value = as<f32>(maxFx) / 65536.0f;
        ax.flags = flags;
        ax.name_id = nameId;
        m_axes.push_back(ax);
        m_user_coords.push_back(ax.default_value);
        m_norm_coords.push_back(0.0f);
    }

    const usize instBase = axesBase + as<usize>(axisCount) * axisSize;
    if (instCount > 0u && instSize >= 4u + axisCount * 4u) {
        for (u16 i = 0u; i < instCount; ++i) {
            const usize rec = instBase + as<usize>(i) * instSize;
            u16 subId = 0u;
            if (!read_u16(rec, subId)) break;
            NamedInstance inst(m_alloc);
            inst.subfamily_name_id = subId;
            bool ok = true;
            for (u16 a = 0u; a < axisCount; ++a) {
                i32 cFx = 0;
                if (!read_i32(rec + 4u + as<usize>(a) * 4u, cFx)) {
                    ok = false;
                    break;
                }
                inst.coords.push_back(as<f32>(cFx) / 65536.0f);
            }
            if (ok) {
                m_named_instances.push_back(move(inst));
            }
        }
    }

    m_has_active_variation = false;
    return true;
}

bool FontFace::parse_avar(u32 offset, u32 length) {
    if (length < 8u || m_axes.empty()) return false;
    u16 major = 0u, axisCount = 0u;
    if (!read_u16(offset, major) || major != 1u ||
        !read_u16(as<usize>(offset) + 6u, axisCount) ||
        axisCount != m_axes.size()) {
        return false;
    }

    m_avar_maps.clear();
    m_avar_maps.reserve(axisCount);
    for (u16 a = 0u; a < axisCount; ++a) {
        m_avar_maps.push_back(Array<AvarSegment>(m_alloc));
    }
    usize cursor = as<usize>(offset) + 8u;
    for (u16 a = 0u; a < axisCount; ++a) {
        u16 mapCount = 0u;
        if (!read_u16(cursor, mapCount)) {
            m_avar_maps.clear();
            return false;
        }
        cursor += 2u;
        m_avar_maps[a].reserve(mapCount);
        for (u16 m = 0u; m < mapCount; ++m) {
            i16 fromC = 0, toC = 0;
            if (!read_i16(cursor, fromC) || !read_i16(cursor + 2u, toC)) {
                m_avar_maps.clear();
                return false;
            }
            cursor += 4u;
            m_avar_maps[a].push_back(AvarSegment{
                as<f32>(fromC) / 16384.0f,
                as<f32>(toC) / 16384.0f
            });
        }
    }
    return true;
}

bool FontFace::parse_gvar(u32 offset, u32 length) noexcept {
    if (length < 20u) return false;
    u16 major = 0u;
    if (!read_u16(offset, major) || major != 1u ||
        !read_u16(as<usize>(offset) + 4u, m_gvar_axis_count) ||
        !read_u16(as<usize>(offset) + 6u, m_gvar_shared_tuple_count) ||
        !read_u32(as<usize>(offset) + 8u, m_gvar_shared_tuples_offset) ||
        !read_u16(as<usize>(offset) + 12u, m_gvar_glyph_count) ||
        !read_u16(as<usize>(offset) + 14u, m_gvar_flags) ||
        !read_u32(as<usize>(offset) + 16u, m_gvar_data_array_offset)) {
        return false;
    }
    if (m_gvar_axis_count != m_axes.size()) {
        m_gvar_offset = 0u;
        return false;
    }
    m_gvar_offset = offset;
    m_gvar_length = length;
    return true;
}

bool FontFace::parse_hvar(u32 offset, u32 length) noexcept {
    if (length < 20u) return false;
    u16 major = 0u;
    u32 ivsRel = 0u, advMapRel = 0u;
    if (!read_u16(offset, major) || major != 1u ||
        !read_u32(as<usize>(offset) + 4u, ivsRel) ||
        !read_u32(as<usize>(offset) + 8u, advMapRel) ||
        ivsRel == 0u) {
        return false;
    }
    m_hvar_offset = offset;
    m_hvar_ivs_offset = offset + ivsRel;
    m_hvar_adv_map_offset = (advMapRel != 0u) ? (offset + advMapRel) : 0u;
    return true;
}

f32 FontFace::normalize_axis_value(usize axis_idx, f32 user_value) const noexcept {
    const VariationAxis& ax = m_axes[axis_idx];
    const f32 v = clamp(user_value, ax.min_value, ax.max_value);
    f32 norm = 0.0f;
    if (v < ax.default_value && ax.default_value > ax.min_value) {
        norm = (v - ax.default_value) / (ax.default_value - ax.min_value);
    } else if (v > ax.default_value && ax.max_value > ax.default_value) {
        norm = (v - ax.default_value) / (ax.max_value - ax.default_value);
    }

    if (axis_idx < m_avar_maps.size() && m_avar_maps[axis_idx].size() >= 2u) {
        const auto& segs = m_avar_maps[axis_idx];
        if (norm <= segs[0].from_coord) {
            return segs[0].to_coord;
        }
        const usize last = segs.size() - 1u;
        if (norm >= segs[last].from_coord) {
            return segs[last].to_coord;
        }
        for (usize i = 0u; i + 1u < segs.size(); ++i) {
            if (norm >= segs[i].from_coord && norm <= segs[i + 1u].from_coord) {
                const f32 span = segs[i + 1u].from_coord - segs[i].from_coord;
                if (span <= 1.0e-6f) return segs[i].to_coord;
                const f32 t = (norm - segs[i].from_coord) / span;
                return segs[i].to_coord + t * (segs[i + 1u].to_coord - segs[i].to_coord);
            }
        }
    }
    return clamp(norm, -1.0f, 1.0f);
}

void FontFace::update_has_active_variation() noexcept {
    bool active = false;
    for (usize i = 0u; i < m_norm_coords.size(); ++i) {
        if (abs(m_norm_coords[i]) > 1.0e-5f) {
            active = true;
            break;
        }
    }
    m_has_active_variation = active;
}

Error FontFace::set_variation(u32 axis_tag, f32 user_value) noexcept {
    if (!is_finite(user_value)) {
        return Error{ErrorCode::InvalidArgument, 0};
    }
    for (usize i = 0u; i < m_axes.size(); ++i) {
        if (m_axes[i].tag == axis_tag) {
            m_user_coords[i] = clamp(user_value, m_axes[i].min_value, m_axes[i].max_value);
            m_norm_coords[i] = normalize_axis_value(i, m_user_coords[i]);
            update_has_active_variation();
            return Error::ok();
        }
    }
    return Error{ErrorCode::NotFound, 0};
}

Error FontFace::set_variations(ArrayRef<VariationCoord> coords) noexcept {
    for (usize i = 0u; i < coords.size(); ++i) {
        KEEL_TRY(set_variation(coords[i].tag, coords[i].value));
    }
    return Error::ok();
}

Error FontFace::set_named_instance(usize instance_index) noexcept {
    if (instance_index >= m_named_instances.size()) {
        return Error{ErrorCode::OutOfRange, 0};
    }
    const auto& inst = m_named_instances[instance_index];
    const usize n = min(inst.coords.size(), m_axes.size());
    for (usize i = 0u; i < n; ++i) {
        m_user_coords[i] = clamp(inst.coords[i], m_axes[i].min_value, m_axes[i].max_value);
        m_norm_coords[i] = normalize_axis_value(i, m_user_coords[i]);
    }
    update_has_active_variation();
    return Error::ok();
}

void FontFace::reset_variations() noexcept {
    for (usize i = 0u; i < m_axes.size(); ++i) {
        m_user_coords[i] = m_axes[i].default_value;
        m_norm_coords[i] = 0.0f;
    }
    m_has_active_variation = false;
}

f32 FontFace::evaluate_item_variation_store(
    u32 ivs_off,
    u16 outer_idx,
    u16 inner_idx
) const noexcept {
    if (ivs_off == 0u) return 0.0f;
    const usize base = as<usize>(ivs_off);
    u16 fmt = 0u, ivdCount = 0u;
    u32 regListRel = 0u;
    if (!read_u16(base, fmt) || fmt != 1u ||
        !read_u32(base + 2u, regListRel) ||
        !read_u16(base + 6u, ivdCount) ||
        outer_idx >= ivdCount) {
        return 0.0f;
    }

    u32 ivdRel = 0u;
    if (!read_u32(base + 8u + as<usize>(outer_idx) * 4u, ivdRel) || ivdRel == 0u) {
        return 0.0f;
    }
    const usize ivdOff = base + ivdRel;
    u16 itemCount = 0u, wordDeltaCount = 0u, regionIdxCount = 0u;
    if (!read_u16(ivdOff, itemCount) || !read_u16(ivdOff + 2u, wordDeltaCount) ||
        !read_u16(ivdOff + 4u, regionIdxCount) || inner_idx >= itemCount) {
        return 0.0f;
    }

    const bool longWords = (wordDeltaCount & 0x8000u) != 0u;
    const u16 shortCount = wordDeltaCount & 0x7FFFu;
    if (shortCount > regionIdxCount) return 0.0f;

    const usize regListBase = base + regListRel;
    u16 regAxisCount = 0u, regCount = 0u;
    if (!read_u16(regListBase, regAxisCount) || !read_u16(regListBase + 2u, regCount) ||
        regAxisCount != m_norm_coords.size()) {
        return 0.0f;
    }

    const usize regionIdxsOff = ivdOff + 6u;
    const usize deltaSetOff = regionIdxsOff + as<usize>(regionIdxCount) * 2u;
    const usize rowBytes = longWords
        ? (as<usize>(shortCount) * 4u + as<usize>(regionIdxCount - shortCount) * 2u)
        : (as<usize>(shortCount) * 2u + as<usize>(regionIdxCount - shortCount));
    usize rowPos = deltaSetOff + as<usize>(inner_idx) * rowBytes;

    f32 totalDelta = 0.0f;
    for (u16 r = 0u; r < regionIdxCount; ++r) {
        i32 delta = 0;
        if (longWords) {
            if (r < shortCount) {
                if (!read_i32(rowPos, delta)) break;
                rowPos += 4u;
            } else {
                i16 d16 = 0;
                if (!read_i16(rowPos, d16)) break;
                delta = d16;
                rowPos += 2u;
            }
        } else {
            if (r < shortCount) {
                i16 d16 = 0;
                if (!read_i16(rowPos, d16)) break;
                delta = d16;
                rowPos += 2u;
            } else {
                u8 d8 = 0u;
                if (!read_u8(rowPos++, d8)) break;
                delta = as<i8>(d8);
            }
        }
        if (delta == 0) continue;

        u16 regIdx = 0u;
        if (!read_u16(regionIdxsOff + as<usize>(r) * 2u, regIdx) || regIdx >= regCount) continue;

        const usize regOff = regListBase + 4u + as<usize>(regIdx) * as<usize>(regAxisCount) * 6u;
        f32 scalar = 1.0f;
        for (u16 a = 0u; a < regAxisCount; ++a) {
            i16 s14 = 0, p14 = 0, e14 = 0;
            const usize axOff = regOff + as<usize>(a) * 6u;
            if (!read_i16(axOff, s14) || !read_i16(axOff + 2u, p14) || !read_i16(axOff + 4u, e14)) {
                scalar = 0.0f;
                break;
            }
            const f32 start = as<f32>(s14) / 16384.0f;
            const f32 peak = as<f32>(p14) / 16384.0f;
            const f32 end = as<f32>(e14) / 16384.0f;
            const f32 v = m_norm_coords[a];

            if (peak == 0.0f) continue;
            if (start > peak || peak > end || (start < 0.0f && end > 0.0f)) continue;
            if (v == peak) continue;
            if (v <= start || v >= end) {
                scalar = 0.0f;
                break;
            }
            if (v < peak) {
                scalar *= (v - start) / (peak - start);
            } else {
                scalar *= (end - v) / (end - peak);
            }
        }
        totalDelta += as<f32>(delta) * scalar;
    }
    return totalDelta;
}

f32 FontFace::evaluate_hvar_advance_delta(u32 glyph_index) const noexcept {
    if (!m_has_active_variation || m_hvar_ivs_offset == 0u) return 0.0f;

    u16 outerIdx = 0u;
    u16 innerIdx = as<u16>(glyph_index);

    if (m_hvar_adv_map_offset != 0u) {
        const usize mapOff = as<usize>(m_hvar_adv_map_offset);
        u8 fmt = 0u, entryFmt = 0u;
        if (!read_u8(mapOff, fmt) || !read_u8(mapOff + 1u, entryFmt)) return 0.0f;

        u32 mapCount = 0u;
        usize entriesOff = 0u;
        if (fmt == 0u) {
            u16 mc16 = 0u;
            if (!read_u16(mapOff + 2u, mc16)) return 0.0f;
            mapCount = mc16;
            entriesOff = mapOff + 4u;
        } else if (fmt == 1u) {
            if (!read_u32(mapOff + 2u, mapCount)) return 0.0f;
            entriesOff = mapOff + 6u;
        } else {
            return 0.0f;
        }
        if (mapCount == 0u) return 0.0f;

        const u32 innerBits = as<u32>(entryFmt & 0x0Fu) + 1u;
        const u32 entrySize = as<u32>((entryFmt >> 4u) & 0x03u) + 1u;
        const u32 clampedGid = (glyph_index < mapCount) ? glyph_index : (mapCount - 1u);
        const usize pos = entriesOff + as<usize>(clampedGid) * entrySize;
        u32 val = 0u;
        for (u32 b = 0u; b < entrySize; ++b) {
            u8 byte = 0u;
            if (!read_u8(pos + b, byte)) return 0.0f;
            val = (val << 8u) | byte;
        }
        outerIdx = as<u16>(val >> innerBits);
        innerIdx = as<u16>(val & ((1u << innerBits) - 1u));
    }

    return evaluate_item_variation_store(m_hvar_ivs_offset, outerIdx, innerIdx);
}

void FontFace::apply_gvar_deltas(
    u32 glyph_index,
    const Array<i32>& orig_x,
    const Array<i32>& orig_y,
    const Array<u16>& end_pts,
    u32 num_pts,
    RasterScratch& scratch
) const {
    const u32 totalPts = num_pts + 4u; // + 4 phantom points
    scratch.var_delta_x.assign(totalPts, 0.0f);
    scratch.var_delta_y.assign(totalPts, 0.0f);

    if (!m_has_active_variation || m_gvar_offset == 0u || glyph_index >= m_gvar_glyph_count) {
        return;
    }

    const usize gvarBase = as<usize>(m_gvar_offset);
    u32 d0 = 0u, d1 = 0u;
    if ((m_gvar_flags & 0x0001u) == 0u) {
        u16 w0 = 0u, w1 = 0u;
        const usize offPos = gvarBase + 20u + as<usize>(glyph_index) * 2u;
        if (!read_u16(offPos, w0) || !read_u16(offPos + 2u, w1)) return;
        d0 = as<u32>(w0) * 2u;
        d1 = as<u32>(w1) * 2u;
    } else {
        const usize offPos = gvarBase + 20u + as<usize>(glyph_index) * 4u;
        if (!read_u32(offPos, d0) || !read_u32(offPos + 4u, d1)) return;
    }
    if (d1 <= d0) return;

    const usize gDataStart = gvarBase + m_gvar_data_array_offset + d0;
    const usize gDataEnd = gvarBase + m_gvar_data_array_offset + d1;
    if (gDataEnd > m_data.size() || gDataStart + 4u > gDataEnd) return;

    u16 tupleVarCountWord = 0u, serRel = 0u;
    if (!read_u16(gDataStart, tupleVarCountWord) || !read_u16(gDataStart + 2u, serRel)) return;

    const u16 tupleCount = tupleVarCountWord & 0x0FFFu;
    const bool hasSharedPoints = (tupleVarCountWord & 0x8000u) != 0u;
    usize hdrCursor = gDataStart + 4u;
    usize serCursor = gDataStart + serRel;
    if (serCursor > gDataEnd) return;

    auto readPackedPointNumbers = [&](usize& pos, usize limit, Array<u32>& outPts, bool& outAll) -> bool {
        outPts.clear();
        outAll = false;
        if (pos >= limit) return false;
        u8 b0 = 0u;
        if (!read_u8(pos++, b0)) return false;
        if (b0 == 0u) {
            outAll = true;
            return true;
        }
        u32 count = b0;
        if ((b0 & 0x80u) != 0u) {
            u8 b1 = 0u;
            if (pos >= limit || !read_u8(pos++, b1)) return false;
            count = (as<u32>(b0 & 0x7Fu) << 8u) | b1;
        }
        outPts.reserve(count);
        u32 curPt = 0u;
        while (outPts.size() < count && pos < limit) {
            u8 ctrl = 0u;
            if (!read_u8(pos++, ctrl)) return false;
            const bool is16 = (ctrl & 0x80u) != 0u;
            const u32 run = as<u32>(ctrl & 0x7Fu) + 1u;
            for (u32 r = 0u; r < run && outPts.size() < count; ++r) {
                if (is16) {
                    u16 d16 = 0u;
                    if (pos + 2u > limit || !read_u16(pos, d16)) return false;
                    pos += 2u;
                    curPt += d16;
                } else {
                    u8 d8 = 0u;
                    if (pos >= limit || !read_u8(pos++, d8)) return false;
                    curPt += d8;
                }
                outPts.push_back(curPt);
            }
        }
        return true;
    };

    auto readPackedDeltas = [&](usize& pos, usize limit, u32 count, Array<f32>& dst, const Array<u32>& ptIdxs, bool allPts) -> bool {
        u32 decoded = 0u;
        while (decoded < count && pos < limit) {
            u8 ctrl = 0u;
            if (!read_u8(pos++, ctrl)) return false;
            const u32 run = as<u32>(ctrl & 0x3Fu) + 1u;
            const bool isZero = (ctrl & 0x80u) != 0u;
            const bool isWord = (ctrl & 0x40u) != 0u;
            for (u32 r = 0u; r < run && decoded < count; ++r) {
                i32 val = 0;
                if (!isZero) {
                    if (isWord) {
                        i16 v16 = 0;
                        if (pos + 2u > limit || !read_i16(pos, v16)) return false;
                        pos += 2u;
                        val = v16;
                    } else {
                        u8 v8 = 0u;
                        if (pos >= limit || !read_u8(pos++, v8)) return false;
                        val = as<i8>(v8);
                    }
                }
                const u32 targetIdx = allPts ? decoded : ptIdxs[decoded];
                if (targetIdx < totalPts) {
                    dst[targetIdx] = as<f32>(val);
                }
                ++decoded;
            }
        }
        return true;
    };

    scratch.shared_point_indices.clear();
    bool sharedAll = true;
    if (hasSharedPoints) {
        if (!readPackedPointNumbers(serCursor, gDataEnd, scratch.shared_point_indices, sharedAll)) return;
    }

    const usize axisCount = m_norm_coords.size();
    SmallArray<f32, 8> peakTuple;
    SmallArray<f32, 8> startTuple;
    SmallArray<f32, 8> endTuple;

    for (u16 t = 0u; t < tupleCount; ++t) {
        u16 varDataSize = 0u, tupleIdxWord = 0u;
        if (hdrCursor + 4u > gDataEnd || !read_u16(hdrCursor, varDataSize) || !read_u16(hdrCursor + 2u, tupleIdxWord)) {
            break;
        }
        hdrCursor += 4u;

        const bool embeddedPeak = (tupleIdxWord & 0x8000u) != 0u;
        const bool hasInterm = (tupleIdxWord & 0x4000u) != 0u;
        const bool privatePts = (tupleIdxWord & 0x2000u) != 0u;
        const u16 sharedIdx = tupleIdxWord & 0x0FFFu;

        peakTuple.clear();
        if (embeddedPeak) {
            for (usize a = 0u; a < axisCount; ++a) {
                i16 p14 = 0;
                if (!read_i16(hdrCursor, p14)) return;
                hdrCursor += 2u;
                peakTuple.push_back(as<f32>(p14) / 16384.0f);
            }
        } else {
            if (sharedIdx >= m_gvar_shared_tuple_count) {
                serCursor += varDataSize;
                continue;
            }
            const usize sOff = gvarBase + m_gvar_shared_tuples_offset + as<usize>(sharedIdx) * axisCount * 2u;
            for (usize a = 0u; a < axisCount; ++a) {
                i16 p14 = 0;
                if (!read_i16(sOff + a * 2u, p14)) return;
                peakTuple.push_back(as<f32>(p14) / 16384.0f);
            }
        }

        startTuple.clear();
        endTuple.clear();
        if (hasInterm) {
            for (usize a = 0u; a < axisCount; ++a) {
                i16 s14 = 0;
                if (!read_i16(hdrCursor, s14)) return;
                hdrCursor += 2u;
                startTuple.push_back(as<f32>(s14) / 16384.0f);
            }
            for (usize a = 0u; a < axisCount; ++a) {
                i16 e14 = 0;
                if (!read_i16(hdrCursor, e14)) return;
                hdrCursor += 2u;
                endTuple.push_back(as<f32>(e14) / 16384.0f);
            }
        }

        const usize tupleSerStart = serCursor;
        const usize tupleSerEnd = min(serCursor + varDataSize, gDataEnd);
        serCursor = tupleSerEnd;

        // Compute tuple scalar weight
        f32 scalar = 1.0f;
        for (usize a = 0u; a < axisCount; ++a) {
            const f32 p = peakTuple[a];
            const f32 v = m_norm_coords[a];
            if (p == 0.0f) continue;
            const f32 start = hasInterm ? startTuple[a] : min(0.0f, p);
            const f32 end = hasInterm ? endTuple[a] : max(0.0f, p);
            if (v == p) continue;
            if (v == 0.0f || v <= start || v >= end) {
                scalar = 0.0f;
                break;
            }
            if (v < p) {
                scalar *= (v - start) / (p - start);
            } else {
                scalar *= (end - v) / (end - p);
            }
        }
        if (scalar == 0.0f) continue;

        usize pos = tupleSerStart;
        bool allPts = sharedAll;
        const Array<u32>* activePts = &scratch.shared_point_indices;
        if (privatePts) {
            if (!readPackedPointNumbers(pos, tupleSerEnd, scratch.var_point_indices, allPts)) continue;
            activePts = &scratch.var_point_indices;
        }

        const u32 deltaCount = allPts ? totalPts : as<u32>(activePts->size());
        scratch.tuple_delta_x.assign(totalPts, 0.0f);
        scratch.tuple_delta_y.assign(totalPts, 0.0f);

        if (!readPackedDeltas(pos, tupleSerEnd, deltaCount, scratch.tuple_delta_x, *activePts, allPts)) continue;
        if (!readPackedDeltas(pos, tupleSerEnd, deltaCount, scratch.tuple_delta_y, *activePts, allPts)) continue;

        // Interpolate untouched contour points (IUP) when a sparse point set was supplied
        if (!allPts && num_pts > 0u) {
            scratch.var_touched.assign(num_pts, 0u);
            for (usize i = 0u; i < activePts->size(); ++i) {
                const u32 idx = (*activePts)[i];
                if (idx < num_pts) scratch.var_touched[idx] = 1u;
            }
            u32 startIdx = 0u;
            for (usize c = 0u; c < end_pts.size(); ++c) {
                const u32 endIdx = end_pts[c];
                if (endIdx >= num_pts || endIdx < startIdx) break;
                apply_iup_axis(orig_x, scratch.tuple_delta_x, scratch.var_touched, startIdx, endIdx);
                apply_iup_axis(orig_y, scratch.tuple_delta_y, scratch.var_touched, startIdx, endIdx);
                startIdx = endIdx + 1u;
            }
        }

        for (u32 i = 0u; i < totalPts; ++i) {
            scratch.var_delta_x[i] += scratch.tuple_delta_x[i] * scalar;
            scratch.var_delta_y[i] += scratch.tuple_delta_y[i] * scalar;
        }
    }
}

// ==============================================================================
// Unrasterized Metrics & Kerning
// ==============================================================================

u16 FontFace::advance_width_units(u32 glyph_index) const noexcept {
    if (!m_valid || m_hmtx_offset == 0u || m_num_h_metrics == 0u) {
        return m_units_per_em / 2u;
    }
    const u32 clamped =
        (glyph_index < m_num_h_metrics) ? glyph_index : (as<u32>(m_num_h_metrics) - 1u);
    u16 adv = 0u;
    if (!read_u16(as<usize>(m_hmtx_offset) + as<usize>(clamped) * 4u, adv)) {
        return m_units_per_em / 2u;
    }
    if (m_has_active_variation && m_hvar_ivs_offset != 0u) {
        const i32 adj = as<i32>(adv) + round_i32(evaluate_hvar_advance_delta(glyph_index));
        return as<u16>(clamp(adj, 0, 65535));
    }
    return adv;
}

i16 FontFace::left_side_bearing_units(u32 glyph_index) const noexcept {
    if (!m_valid || m_hmtx_offset == 0u || m_num_h_metrics == 0u) {
        return 0;
    }
    i16 lsb = 0;
    if (glyph_index < m_num_h_metrics) {
        (void)read_i16(as<usize>(m_hmtx_offset) + as<usize>(glyph_index) * 4u + 2u, lsb);
    } else {
        const usize tail_off = as<usize>(m_hmtx_offset) + as<usize>(m_num_h_metrics) * 4u +
                               as<usize>(glyph_index - m_num_h_metrics) * 2u;
        (void)read_i16(tail_off, lsb);
    }
    return lsb;
}

f32 FontFace::advance_width_px(u32 glyph_index, f32 font_size_px, Hinting hinting,
                               bool synthetic_bold) const noexcept {
    if (!m_valid || !(font_size_px > 0.0f) || m_units_per_em == 0u) {
        return 0.0f;
    }
    const f32 scale = font_size_px / as<f32>(m_units_per_em);
    f32 adv_px = as<f32>(advance_width_units(glyph_index)) * scale;
    if (hinting == Hinting::Normal) {
        adv_px = round(adv_px);
    }
    if (synthetic_bold) {
        if (!m_is_cff) {
            adv_px += font_size_px * 0.042f;
        } else {
            const f32 bold_radius_px = clamp(font_size_px / 22.0f, 0.45f, 2.2f);
            adv_px += bold_radius_px * 0.85f;
        }
    }
    return adv_px;
}

f32 FontFace::kerning_px(u32 left_glyph, u32 right_glyph, f32 font_size_px,
                         Hinting hinting) const noexcept {
    if (!m_valid || !(font_size_px > 0.0f) || m_units_per_em == 0u) {
        return 0.0f;
    }
    const i32 units = kerning_units(left_glyph, right_glyph);
    if (units == 0) return 0.0f;
    const f32 px = as<f32>(units) * (font_size_px / as<f32>(m_units_per_em));
    return (hinting == Hinting::Normal) ? round(px) : px;
}

Result<GlyphMetrics> FontFace::glyph_metrics(u32 glyph_index, f32 font_size_px, Hinting hinting,
                                             RasterScratch* scratch) const {
    if (!m_valid || !(font_size_px > 0.0f) || m_units_per_em == 0u ||
        glyph_index >= m_num_glyphs) {
        return Error{ErrorCode::InvalidArgument};
    }

    GlyphMetrics out{};
    const f32 scale = font_size_px / as<f32>(m_units_per_em);
    out.advance_px = advance_width_px(glyph_index, font_size_px, hinting, false);
    out.lsb_px = as<f32>(left_side_bearing_units(glyph_index)) * scale;

    if (!m_is_cff && !m_has_active_variation) {
        u32 g_off = 0u, g_len = 0u;
        if (!get_glyph_byte_range(glyph_index, g_off, g_len)) {
            return Error{ErrorCode::InvalidData};
        }
        if (g_len >= 10u) {
            i16 x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            if (!read_i16(as<usize>(g_off) + 2u, x0) || !read_i16(as<usize>(g_off) + 4u, y0) ||
                !read_i16(as<usize>(g_off) + 6u, x1) || !read_i16(as<usize>(g_off) + 8u, y1)) {
                return Error{ErrorCode::InvalidData};
            }
            Transform2D xf = make_transform(font_size_px, RasterOptions{.hinting = hinting});
            if (xf.hint.enabled) {
                xf.hint.use_x_height = bbox_top_uses_x_height(
                    as<f32>(y1), xf.hint.x_height_units, xf.hint.cap_height_units,
                    as<f32>(m_units_per_em));
            }
            out.min_x = as<f32>(x0) * scale;
            out.max_x = as<f32>(x1) * scale;
            out.min_y = -xf.transform_y_up(as<f32>(y1));
            out.max_y = -xf.transform_y_up(as<f32>(y0));
            out.empty = (out.max_x <= out.min_x || out.max_y <= out.min_y);
            return out;
        }
        out.empty = true;
        return out;
    }

    // Variable TTF or CFF: compute exact bbox from outline segments
    ArenaTemp tmp_arena = get_scratch(m_alloc);
    RasterScratch local_scratch(scratch ? nullptr : tmp_arena.allocator());
    RasterScratch& sc = scratch ? *scratch : local_scratch;
    sc.segments.clear();

    OutlineBuilder ob{};
    ob.segments = &sc.segments;
    const Transform2D xf = make_transform(font_size_px, RasterOptions{.hinting = hinting});
    const bool ok =
        m_is_cff ? extract_cff_glyph_outline(glyph_index, xf, 0.5f, ob)
                 : extract_ttf_glyph_outline(glyph_index, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, xf,
                                             0.5f, 0u, ob, sc);
    if (!ok) {
        return Error{ErrorCode::InvalidData};
    }
    if (sc.segments.empty()) {
        out.empty = true;
        return out;
    }
    f32 min_x = 1.0e9f, max_x = -1.0e9f, min_y = 1.0e9f, max_y = -1.0e9f;
    for (usize i = 0u; i < sc.segments.size(); ++i) {
        const auto& s = sc.segments[i];
        min_x = min(min_x, min(s.x0, s.x1));
        max_x = max(max_x, max(s.x0, s.x1));
        min_y = min(min_y, min(s.y0, s.y1));
        max_y = max(max_y, max(s.y0, s.y1));
    }
    out.min_x = min_x;
    out.max_x = max_x;
    out.min_y = min_y;
    out.max_y = max_y;
    out.empty = (max_x <= min_x || max_y <= min_y);
    return out;
}

// ==============================================================================
// Kerning: Legacy `kern` (Format 0) + OpenType `GPOS` PairPos (Format 1 & 2)
// ==============================================================================

bool FontFace::parse_gpos(u32 offset, u32 length) {
    if (length < 10u) return false;
    u16 feat_off = 0u, lookup_list_off = 0u;
    if (!read_u16(as<usize>(offset) + 6u, feat_off) ||
        !read_u16(as<usize>(offset) + 8u, lookup_list_off)) {
        return false;
    }

    const usize feat_base = as<usize>(offset) + feat_off;
    const usize lookup_base = as<usize>(offset) + lookup_list_off;

    u16 feat_count = 0u, total_lookups = 0u;
    if (!read_u16(feat_base, feat_count) || !read_u16(lookup_base, total_lookups) ||
        total_lookups == 0u) {
        return false;
    }

    ArenaTemp tmp_arena = get_scratch(m_alloc);
    Array<u16> kern_lookup_indices(tmp_arena.allocator());
    for (u16 f = 0u; f < feat_count; ++f) {
        const usize rec_off = feat_base + 2u + as<usize>(f) * 6u;
        u32 tag = 0u;
        u16 f_rel = 0u;
        if (!read_u32(rec_off, tag) || !read_u16(rec_off + 4u, f_rel)) break;
        if (tag != make_tag('k', 'e', 'r', 'n')) continue;

        const usize f_tbl = feat_base + f_rel;
        u16 l_count = 0u;
        if (!read_u16(f_tbl + 2u, l_count)) continue;
        for (u16 i = 0u; i < l_count; ++i) {
            u16 l_idx = 0u;
            if (!read_u16(f_tbl + 4u + as<usize>(i) * 2u, l_idx) || l_idx >= total_lookups) {
                continue;
            }
            bool exists = false;
            for (usize j = 0u; j < kern_lookup_indices.size(); ++j) {
                if (kern_lookup_indices[j] == l_idx) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                kern_lookup_indices.push_back(l_idx);
            }
        }
    }

    for (usize i = 0u; i < kern_lookup_indices.size(); ++i) {
        u16 l_rel = 0u;
        if (!read_u16(lookup_base + 2u + as<usize>(kern_lookup_indices[i]) * 2u, l_rel)) continue;
        const usize l_tbl = lookup_base + l_rel;
        u16 l_type = 0u, sub_count = 0u;
        if (!read_u16(l_tbl, l_type) || !read_u16(l_tbl + 4u, sub_count)) continue;

        for (u16 s = 0u; s < sub_count; ++s) {
            u16 s_rel = 0u;
            if (!read_u16(l_tbl + 6u + as<usize>(s) * 2u, s_rel)) continue;
            usize sub_abs = l_tbl + s_rel;
            u16 eff_type = l_type;

            if (eff_type == 9u) {
                u16 ext_fmt = 0u, ext_type = 0u;
                u32 ext_off = 0u;
                if (!read_u16(sub_abs, ext_fmt) || ext_fmt != 1u ||
                    !read_u16(sub_abs + 2u, ext_type) || !read_u32(sub_abs + 4u, ext_off)) {
                    continue;
                }
                eff_type = ext_type;
                sub_abs += ext_off;
            }

            if (eff_type == 2u && sub_abs < m_data.size()) {
                m_gpos_kern_lookups.push_back(as<u32>(sub_abs));
            }
        }
    }

    return !m_gpos_kern_lookups.empty();
}

i32 FontFace::lookup_coverage_index(u32 cov_off, u32 glyph_id) const noexcept {
    const usize base = as<usize>(cov_off);
    u16 fmt = 0u, count = 0u;
    if (!read_u16(base, fmt) || !read_u16(base + 2u, count) || count == 0u) return -1;

    if (fmt == 1u) {
        u32 lo = 0u, hi = count;
        while (lo < hi) {
            const u32 mid = lo + ((hi - lo) >> 1u);
            u16 g = 0u;
            if (!read_u16(base + 4u + as<usize>(mid) * 2u, g)) return -1;
            if (glyph_id < g) hi = mid;
            else if (glyph_id > g) lo = mid + 1u;
            else return as<i32>(mid);
        }
        return -1;
    }

    if (fmt == 2u) {
        u32 lo = 0u, hi = count;
        while (lo < hi) {
            const u32 mid = lo + ((hi - lo) >> 1u);
            const usize r_off = base + 4u + as<usize>(mid) * 6u;
            u16 start_g = 0u, end_g = 0u, start_cov = 0u;
            if (!read_u16(r_off, start_g) || !read_u16(r_off + 2u, end_g) ||
                !read_u16(r_off + 4u, start_cov)) {
                return -1;
            }
            if (glyph_id < start_g) hi = mid;
            else if (glyph_id > end_g) lo = mid + 1u;
            else return as<i32>(start_cov) + as<i32>(glyph_id - start_g);
        }
    }

    return -1;
}

u16 FontFace::lookup_class_def(u32 class_def_off, u32 glyph_id) const noexcept {
    const usize base = as<usize>(class_def_off);
    u16 fmt = 0u;
    if (!read_u16(base, fmt)) return 0u;

    if (fmt == 1u) {
        u16 start_g = 0u, count = 0u;
        if (!read_u16(base + 2u, start_g) || !read_u16(base + 4u, count)) return 0u;
        if (glyph_id < start_g || glyph_id >= as<u32>(start_g) + as<u32>(count)) return 0u;
        u16 cls = 0u;
        (void)read_u16(base + 6u + as<usize>(glyph_id - start_g) * 2u, cls);
        return cls;
    }

    if (fmt == 2u) {
        u16 count = 0u;
        if (!read_u16(base + 2u, count) || count == 0u) return 0u;
        u32 lo = 0u, hi = count;
        while (lo < hi) {
            const u32 mid = lo + ((hi - lo) >> 1u);
            const usize r_off = base + 4u + as<usize>(mid) * 6u;
            u16 start_g = 0u, end_g = 0u, cls = 0u;
            if (!read_u16(r_off, start_g) || !read_u16(r_off + 2u, end_g) ||
                !read_u16(r_off + 4u, cls)) {
                return 0u;
            }
            if (glyph_id < start_g) hi = mid;
            else if (glyph_id > end_g) lo = mid + 1u;
            else return cls;
        }
    }

    return 0u;
}

i32 FontFace::lookup_gpos_kern_subtable(u32 subtable_off, u32 left_glyph,
                                        u32 right_glyph) const noexcept {
    const usize base = as<usize>(subtable_off);
    u16 fmt = 0u, cov_rel = 0u, vf1 = 0u, vf2 = 0u;
    if (!read_u16(base, fmt) || !read_u16(base + 2u, cov_rel) || !read_u16(base + 4u, vf1) ||
        !read_u16(base + 6u, vf2)) {
        return 0;
    }
    if ((vf1 & 0x0004u) == 0u) {
        return 0;
    }

    const i32 cov_idx = lookup_coverage_index(as<u32>(base + cov_rel), left_glyph);
    if (cov_idx < 0) return 0;

    const usize vr1_size = as<usize>(popcount8(vf1)) * 2u;
    const usize vr2_size = as<usize>(popcount8(vf2)) * 2u;
    const usize x_adv_rel = as<usize>(popcount8(vf1 & 0x0003u)) * 2u;

    if (fmt == 1u) {
        u16 pair_set_count = 0u;
        if (!read_u16(base + 8u, pair_set_count) || as<u32>(cov_idx) >= pair_set_count) return 0;
        u16 ps_rel = 0u;
        if (!read_u16(base + 10u + as<usize>(cov_idx) * 2u, ps_rel)) return 0;
        const usize ps_base = base + ps_rel;
        u16 pv_count = 0u;
        if (!read_u16(ps_base, pv_count) || pv_count == 0u) return 0;

        const usize rec_size = 2u + vr1_size + vr2_size;
        u32 lo = 0u, hi = pv_count;
        while (lo < hi) {
            const u32 mid = lo + ((hi - lo) >> 1u);
            const usize rec_off = ps_base + 2u + as<usize>(mid) * rec_size;
            u16 second_g = 0u;
            if (!read_u16(rec_off, second_g)) return 0;
            if (right_glyph < second_g) hi = mid;
            else if (right_glyph > second_g) lo = mid + 1u;
            else {
                i16 x_adv = 0;
                if (read_i16(rec_off + 2u + x_adv_rel, x_adv)) return x_adv;
                return 0;
            }
        }
        return 0;
    }

    if (fmt == 2u) {
        u16 cd1_rel = 0u, cd2_rel = 0u, c1_count = 0u, c2_count = 0u;
        if (!read_u16(base + 8u, cd1_rel) || !read_u16(base + 10u, cd2_rel) ||
            !read_u16(base + 12u, c1_count) || !read_u16(base + 14u, c2_count)) {
            return 0;
        }
        const u16 c1 = lookup_class_def(as<u32>(base + cd1_rel), left_glyph);
        const u16 c2 = lookup_class_def(as<u32>(base + cd2_rel), right_glyph);
        if (c1 >= c1_count || c2 >= c2_count) return 0;

        const usize cell_size = vr1_size + vr2_size;
        const usize cell_off =
            base + 16u + (as<usize>(c1) * as<usize>(c2_count) + as<usize>(c2)) * cell_size;
        i16 x_adv = 0;
        if (read_i16(cell_off + x_adv_rel, x_adv)) {
            return x_adv;
        }
    }

    return 0;
}

i32 FontFace::kerning_units(u32 left_glyph, u32 right_glyph) const noexcept {
    if (!m_valid || left_glyph == 0u || right_glyph == 0u) {
        return 0;
    }

    for (usize i = 0u; i < m_gpos_kern_lookups.size(); ++i) {
        const i32 adj = lookup_gpos_kern_subtable(m_gpos_kern_lookups[i], left_glyph, right_glyph);
        if (adj != 0) {
            return adj;
        }
    }

    if (m_kern_offset != 0u && m_kern_length >= 4u) {
        const usize base = as<usize>(m_kern_offset);
        u16 version = 0u, n_tables = 0u;
        if (!read_u16(base, version) || !read_u16(base + 2u, n_tables)) return 0;
        if (version != 0u) return 0;

        usize sub_off = base + 4u;
        const usize kern_end = base + as<usize>(m_kern_length);
        const u32 needle = (left_glyph << 16u) | (right_glyph & 0xFFFFu);

        for (u16 t = 0u; t < n_tables && sub_off + 6u <= kern_end; ++t) {
            u16 sub_len = 0u, cov = 0u;
            if (!read_u16(sub_off + 2u, sub_len) || !read_u16(sub_off + 4u, cov) || sub_len < 6u) {
                break;
            }
            const u16 fmt = as<u16>(cov >> 8u);
            const bool horizontal = (cov & 1u) != 0u;
            const bool cross_stream = (cov & 4u) != 0u;
            if (fmt == 0u && horizontal && !cross_stream && sub_off + 14u <= kern_end) {
                u16 n_pairs = 0u;
                if (read_u16(sub_off + 6u, n_pairs) && n_pairs > 0u) {
                    const usize pairs_start = sub_off + 14u;
                    u32 lo = 0u, hi = n_pairs;
                    while (lo < hi) {
                        const u32 mid = lo + ((hi - lo) >> 1u);
                        u32 key = 0u;
                        if (!read_u32(pairs_start + as<usize>(mid) * 6u, key)) break;
                        if (needle < key) hi = mid;
                        else if (needle > key) lo = mid + 1u;
                        else {
                            i16 val = 0;
                            if (read_i16(pairs_start + as<usize>(mid) * 6u + 4u, val)) {
                                return val;
                            }
                            return 0;
                        }
                    }
                }
            }
            sub_off += sub_len;
        }
    }

    return 0;
}

// ==============================================================================
// TrueType `loca` + `glyf` Outline Extraction (Simple + Composite + `gvar`)
// ==============================================================================

bool FontFace::get_glyph_byte_range(u32 glyph_index, u32& out_off, u32& out_len) const noexcept {
    if (glyph_index >= m_num_glyphs || m_loca_offset == 0u || m_glyf_offset == 0u) {
        return false;
    }
    u32 g0 = 0u, g1 = 0u;
    if (m_index_to_loc_format == 0) {
        u16 w0 = 0u, w1 = 0u;
        const usize pos = as<usize>(m_loca_offset) + as<usize>(glyph_index) * 2u;
        if (!read_u16(pos, w0) || !read_u16(pos + 2u, w1)) return false;
        g0 = as<u32>(w0) * 2u;
        g1 = as<u32>(w1) * 2u;
    } else {
        const usize pos = as<usize>(m_loca_offset) + as<usize>(glyph_index) * 4u;
        if (!read_u32(pos, g0) || !read_u32(pos + 4u, g1)) return false;
    }
    if (g1 < g0 || g1 > m_glyf_length) {
        return false;
    }
    out_off = m_glyf_offset + g0;
    out_len = g1 - g0;
    return true;
}

bool FontFace::extract_ttf_glyph_outline(u32 glyph_index, f32 m00, f32 m01, f32 m10, f32 m11,
                                         f32 tx, f32 ty, const Transform2D& xf, f32 flatness,
                                         u32 depth, OutlineBuilder& out, RasterScratch& scratch,
                                         Array<f32>* out_points_x,
                                         Array<f32>* out_points_y) const {
    if (depth > 16u) return false;
    u32 g_off = 0u, g_len = 0u;
    if (!get_glyph_byte_range(glyph_index, g_off, g_len)) return false;
    if (g_len == 0u) return true;
    if (g_len < 10u) return false;

    i16 num_contours = 0;
    if (!read_i16(g_off, num_contours)) return false;

    if (num_contours > 0) {
        const usize end_pts_off = as<usize>(g_off) + 10u;
        u16 last_end_pt = 0u;
        if (!read_u16(end_pts_off + as<usize>(num_contours - 1) * 2u, last_end_pt)) return false;
        const u32 num_pts = as<u32>(last_end_pt) + 1u;
        if (num_pts == 0u || num_pts > 32768u) return false;

        scratch.end_pts.resize(as<usize>(num_contours));
        for (i16 c = 0; c < num_contours; ++c) {
            if (!read_u16(end_pts_off + as<usize>(c) * 2u, scratch.end_pts[as<usize>(c)])) {
                return false;
            }
        }

        usize cursor = end_pts_off + as<usize>(num_contours) * 2u;
        u16 instr_len = 0u;
        if (!read_u16(cursor, instr_len)) return false;
        cursor += 2u + as<usize>(instr_len);

        scratch.flags.resize(num_pts);
        u32 p = 0u;
        while (p < num_pts) {
            u8 fl = 0u;
            if (!read_u8(cursor++, fl)) return false;
            scratch.flags[p++] = fl;
            if ((fl & 0x08u) != 0u) {
                u8 rep = 0u;
                if (!read_u8(cursor++, rep)) return false;
                for (u32 r = 0u; r < rep && p < num_pts; ++r) {
                    scratch.flags[p++] = fl;
                }
            }
        }

        scratch.raw_x.resize(num_pts);
        scratch.raw_y.resize(num_pts);

        i32 cur_x = 0;
        for (u32 i = 0u; i < num_pts; ++i) {
            const u8 fl = scratch.flags[i];
            if ((fl & 0x02u) != 0u) {
                u8 dx = 0u;
                if (!read_u8(cursor++, dx)) return false;
                cur_x += ((fl & 0x10u) != 0u) ? as<i32>(dx) : -as<i32>(dx);
            } else if ((fl & 0x10u) == 0u) {
                i16 dx = 0;
                if (!read_i16(cursor, dx)) return false;
                cursor += 2u;
                cur_x += dx;
            }
            scratch.raw_x[i] = cur_x;
        }

        i32 cur_y = 0;
        for (u32 i = 0u; i < num_pts; ++i) {
            const u8 fl = scratch.flags[i];
            if ((fl & 0x04u) != 0u) {
                u8 dy = 0u;
                if (!read_u8(cursor++, dy)) return false;
                cur_y += ((fl & 0x20u) != 0u) ? as<i32>(dy) : -as<i32>(dy);
            } else if ((fl & 0x20u) == 0u) {
                i16 dy = 0;
                if (!read_i16(cursor, dy)) return false;
                cursor += 2u;
                cur_y += dy;
            }
            scratch.raw_y[i] = cur_y;
        }

        const bool apply_var = m_has_active_variation && (m_gvar_offset != 0u);
        if (apply_var) {
            apply_gvar_deltas(glyph_index, scratch.raw_x, scratch.raw_y, scratch.end_pts, num_pts,
                              scratch);
        }

        scratch.pts_x.resize(num_pts);
        scratch.pts_y.resize(num_pts);
        for (u32 i = 0u; i < num_pts; ++i) {
            const f32 ux = as<f32>(scratch.raw_x[i]) + (apply_var ? scratch.var_delta_x[i] : 0.0f);
            const f32 uy = as<f32>(scratch.raw_y[i]) + (apply_var ? scratch.var_delta_y[i] : 0.0f);
            scratch.pts_x[i] = m00 * ux + m01 * uy + tx;
            scratch.pts_y[i] = m10 * ux + m11 * uy + ty;
        }

        if (xf.embolden_x > 0.0f || xf.embolden_y > 0.0f) {
            apply_outline_embolden_y_up(scratch.pts_x, scratch.pts_y, scratch.end_pts,
                                        xf.embolden_x, xf.embolden_y, scratch.bold_row_scratch);
        }

        Transform2D eff_xf = xf;
        if (depth == 0u && eff_xf.hint.enabled && m_units_per_em > 0u) {
            eff_xf.hint.use_x_height = contours_have_x_height_top_extremum(
                scratch.pts_x, scratch.pts_y, scratch.end_pts,
                eff_xf.hint.x_height_units, as<f32>(m_units_per_em));
        }

        for (u32 i = 0u; i < num_pts; ++i) {
            const f32 fx = scratch.pts_x[i];
            const f32 fy = scratch.pts_y[i];
            if (out_points_x && out_points_y) {
                out_points_x->push_back(fx);
                out_points_y->push_back(fy);
            }
            const f32 py_up = eff_xf.transform_y_up(fy);
            scratch.pts_x[i] = eff_xf.transform_x(fx, py_up);
            scratch.pts_y[i] = -py_up;
        }

        if (depth == 0u) {
            if (eff_xf.hint.snap_stems) {
                apply_horizontal_stem_snapping(scratch.pts_x, scratch.pts_y, scratch.flags,
                                               scratch.end_pts, eff_xf.hint);
            }
            if (eff_xf.hint.snap_vertical_stems) {
                apply_vertical_stem_snapping(scratch.pts_x, scratch.pts_y, scratch.flags,
                                             scratch.end_pts, eff_xf.hint);
            }
        }

        u32 start_idx = 0u;
        for (i16 c = 0; c < num_contours; ++c) {
            const u32 end_idx = scratch.end_pts[as<usize>(c)];
            if (end_idx >= num_pts || end_idx < start_idx) break;
            const u32 count = end_idx - start_idx + 1u;
            if (count < 2u) {
                start_idx = end_idx + 1u;
                continue;
            }

            auto is_on = [&](u32 idx) noexcept -> bool {
                return (scratch.flags[start_idx + (idx % count)] & 0x01u) != 0u;
            };
            auto px = [&](u32 idx) noexcept -> f32 {
                return scratch.pts_x[start_idx + (idx % count)];
            };
            auto py = [&](u32 idx) noexcept -> f32 {
                return scratch.pts_y[start_idx + (idx % count)];
            };

            f32 sx = 0.0f, sy = 0.0f;
            u32 first_loop_idx = 0u;
            if (is_on(0u)) {
                sx = px(0u);
                sy = py(0u);
                first_loop_idx = 1u;
            } else if (is_on(count - 1u)) {
                sx = px(count - 1u);
                sy = py(count - 1u);
                first_loop_idx = 0u;
            } else {
                sx = 0.5f * (px(count - 1u) + px(0u));
                sy = 0.5f * (py(count - 1u) + py(0u));
                first_loop_idx = 0u;
            }

            out.move_to(sx, sy);

            bool have_off = false;
            f32 off_x = 0.0f, off_y = 0.0f;
            const u32 total_steps =
                is_on(0u) ? (count - 1u) : (is_on(count - 1u) ? (count - 1u) : count);

            for (u32 step = 0u; step < total_steps; ++step) {
                const u32 idx = first_loop_idx + step;
                const f32 cx = px(idx);
                const f32 cy = py(idx);
                if (is_on(idx)) {
                    if (have_off) {
                        out.quad_to(off_x, off_y, cx, cy, flatness);
                        have_off = false;
                    } else {
                        out.line_to(cx, cy);
                    }
                } else {
                    if (have_off) {
                        const f32 mx = 0.5f * (off_x + cx);
                        const f32 my = 0.5f * (off_y + cy);
                        out.quad_to(off_x, off_y, mx, my, flatness);
                    }
                    off_x = cx;
                    off_y = cy;
                    have_off = true;
                }
            }

            if (have_off) {
                out.quad_to(off_x, off_y, sx, sy, flatness);
            }
            out.close_contour();
            start_idx = end_idx + 1u;
        }
        return true;
    }

    if (num_contours < 0) {
        usize cursor = as<usize>(g_off) + 10u;
        ArenaTemp comp_arena = get_scratch(scratch.allocator);
        Allocator* comp_alloc = comp_arena.allocator();
        Array<f32> parent_pts_x(comp_alloc);
        Array<f32> parent_pts_y(comp_alloc);

        constexpr u16 kArg1And2AreWords = 0x0001u;
        constexpr u16 kArgsAreXYValues = 0x0002u;
        constexpr u16 kWeHaveAScale = 0x0008u;
        constexpr u16 kMoreComponents = 0x0020u;
        constexpr u16 kWeHaveAnXAndYScale = 0x0040u;
        constexpr u16 kWeHaveATwoByTwo = 0x0080u;

        // First count components to support composite `gvar` component offset deltas when active
        struct CompDesc {
            u16 flags{0u};
            u16 gid{0u};
            i32 arg1{0};
            i32 arg2{0};
            f32 cm00{1.0f}, cm01{0.0f}, cm10{0.0f}, cm11{1.0f};
        };
        SmallArray<CompDesc, 8> comps;
        bool more = true;
        while (more && comps.size() < 64u) {
            CompDesc cd{};
            if (!read_u16(cursor, cd.flags) || !read_u16(cursor + 2u, cd.gid)) return false;
            cursor += 4u;

            if ((cd.flags & kArg1And2AreWords) != 0u) {
                if ((cd.flags & kArgsAreXYValues) != 0u) {
                    i16 a1 = 0, a2 = 0;
                    if (!read_i16(cursor, a1) || !read_i16(cursor + 2u, a2)) return false;
                    cd.arg1 = a1;
                    cd.arg2 = a2;
                } else {
                    u16 a1 = 0u, a2 = 0u;
                    if (!read_u16(cursor, a1) || !read_u16(cursor + 2u, a2)) return false;
                    cd.arg1 = a1;
                    cd.arg2 = a2;
                }
                cursor += 4u;
            } else {
                if ((cd.flags & kArgsAreXYValues) != 0u) {
                    u8 b1 = 0u, b2 = 0u;
                    if (!read_u8(cursor, b1) || !read_u8(cursor + 1u, b2)) return false;
                    cd.arg1 = as<i8>(b1);
                    cd.arg2 = as<i8>(b2);
                } else {
                    u8 b1 = 0u, b2 = 0u;
                    if (!read_u8(cursor, b1) || !read_u8(cursor + 1u, b2)) return false;
                    cd.arg1 = b1;
                    cd.arg2 = b2;
                }
                cursor += 2u;
            }

            if ((cd.flags & kWeHaveAScale) != 0u) {
                i16 s = 0;
                if (!read_i16(cursor, s)) return false;
                cursor += 2u;
                cd.cm00 = cd.cm11 = as<f32>(s) / 16384.0f;
            } else if ((cd.flags & kWeHaveAnXAndYScale) != 0u) {
                i16 sx = 0, sy = 0;
                if (!read_i16(cursor, sx) || !read_i16(cursor + 2u, sy)) return false;
                cursor += 4u;
                cd.cm00 = as<f32>(sx) / 16384.0f;
                cd.cm11 = as<f32>(sy) / 16384.0f;
            } else if ((cd.flags & kWeHaveATwoByTwo) != 0u) {
                i16 a = 0, b = 0, c = 0, d = 0;
                if (!read_i16(cursor, a) || !read_i16(cursor + 2u, b) ||
                    !read_i16(cursor + 4u, c) || !read_i16(cursor + 6u, d)) {
                    return false;
                }
                cursor += 8u;
                cd.cm00 = as<f32>(a) / 16384.0f;
                cd.cm10 = as<f32>(b) / 16384.0f;
                cd.cm01 = as<f32>(c) / 16384.0f;
                cd.cm11 = as<f32>(d) / 16384.0f;
            }

            comps.push_back(cd);
            more = (cd.flags & kMoreComponents) != 0u;
        }

        // Composite gvar component offset deltas (if present)
        SmallArray<f32, 8> comp_dx;
        SmallArray<f32, 8> comp_dy;
        if (m_has_active_variation && m_gvar_offset != 0u && !comps.empty()) {
            Array<i32> zero_orig(comps.size(), 0, comp_alloc);
            Array<u16> empty_end_pts(comp_alloc);
            apply_gvar_deltas(glyph_index, zero_orig, zero_orig, empty_end_pts,
                              as<u32>(comps.size()), scratch);
            for (usize i = 0u; i < comps.size(); ++i) {
                comp_dx.push_back(scratch.var_delta_x[i]);
                comp_dy.push_back(scratch.var_delta_y[i]);
            }
        }

        Transform2D comp_xf = xf;
        if (depth == 0u && comp_xf.hint.enabled && !comps.empty() && m_units_per_em > 0u) {
            i16 by0 = 0, by1 = 0;
            compute_glyph_units_bbox(comps[0].gid, by0, by1);
            comp_xf.hint.use_x_height = bbox_top_uses_x_height(
                as<f32>(by1) * comps[0].cm11, comp_xf.hint.x_height_units,
                comp_xf.hint.cap_height_units, as<f32>(m_units_per_em));
        }

        for (usize i = 0u; i < comps.size(); ++i) {
            const CompDesc& cd = comps[i];
            f32 ctx = 0.0f, cty = 0.0f;
            if ((cd.flags & kArgsAreXYValues) != 0u) {
                ctx = as<f32>(cd.arg1) + ((i < comp_dx.size()) ? comp_dx[i] : 0.0f);
                cty = as<f32>(cd.arg2) + ((i < comp_dy.size()) ? comp_dy[i] : 0.0f);
            } else {
                Array<f32> comp_pts_x(comp_alloc);
                Array<f32> comp_pts_y(comp_alloc);
                OutlineBuilder dummy{};
                (void)extract_ttf_glyph_outline(cd.gid, cd.cm00, cd.cm01, cd.cm10, cd.cm11, 0.0f,
                                                0.0f, comp_xf, flatness, depth + 1u, dummy, scratch,
                                                &comp_pts_x, &comp_pts_y);
                if (cd.arg1 >= 0 && as<usize>(cd.arg1) < parent_pts_x.size() && cd.arg2 >= 0 &&
                    as<usize>(cd.arg2) < comp_pts_x.size()) {
                    ctx = parent_pts_x[as<usize>(cd.arg1)] - comp_pts_x[as<usize>(cd.arg2)];
                    cty = parent_pts_y[as<usize>(cd.arg1)] - comp_pts_y[as<usize>(cd.arg2)];
                }
            }

            const f32 nm00 = m00 * cd.cm00 + m01 * cd.cm10;
            const f32 nm01 = m00 * cd.cm01 + m01 * cd.cm11;
            const f32 nm10 = m10 * cd.cm00 + m11 * cd.cm10;
            const f32 nm11 = m10 * cd.cm01 + m11 * cd.cm11;
            const f32 ntx = m00 * ctx + m01 * cty + tx;
            const f32 nty = m10 * ctx + m11 * cty + ty;

            (void)extract_ttf_glyph_outline(cd.gid, nm00, nm01, nm10, nm11, ntx, nty, comp_xf, flatness,
                                            depth + 1u, out, scratch, &parent_pts_x,
                                            &parent_pts_y);
        }

        if (out_points_x && out_points_y) {
            for (usize i = 0u; i < parent_pts_x.size(); ++i) {
                out_points_x->push_back(parent_pts_x[i]);
                out_points_y->push_back(parent_pts_y[i]);
            }
        }
        return true;
    }

    return true;
}

// ==============================================================================
// OpenType CFF v1 Parser & Type 2 Charstring Interpreter (.otf)
// ==============================================================================

bool FontFace::parse_cff_index(usize off, CffIndex& out) const noexcept {
    out = CffIndex{};
    u16 count = 0u;
    if (!read_u16(off, count)) return false;
    out.count = count;
    if (count == 0u) {
        out.end_offset = as<u32>(off + 2u);
        return true;
    }
    u8 off_size = 0u;
    if (!read_u8(off + 2u, off_size) || off_size < 1u || off_size > 4u) return false;
    out.off_size = off_size;
    out.offsets_start = as<u32>(off + 3u);
    out.data_start = as<u32>(off + 3u + as<usize>(count + 1u) * as<usize>(off_size));

    const usize last_off_pos =
        as<usize>(out.offsets_start) + as<usize>(count) * as<usize>(off_size);
    if (last_off_pos + off_size > m_data.size()) return false;
    u32 last_val = 0u;
    for (u8 b = 0u; b < off_size; ++b) {
        u8 byte = 0u;
        if (!read_u8(last_off_pos + b, byte)) return false;
        last_val = (last_val << 8u) | byte;
    }
    if (last_val < 1u) return false;
    const usize end_off = as<usize>(out.data_start) + as<usize>(last_val - 1u);
    if (end_off > m_data.size()) return false;
    out.end_offset = as<u32>(end_off);
    return true;
}

bool FontFace::get_cff_index_item(const CffIndex& idx, u32 i, u32& out_off,
                                  u32& out_len) const noexcept {
    if (i >= idx.count || idx.off_size < 1u || idx.off_size > 4u) return false;
    auto read_off = [&](u32 k, u32& val) noexcept -> bool {
        const usize pos =
            as<usize>(idx.offsets_start) + as<usize>(k) * as<usize>(idx.off_size);
        val = 0u;
        for (u8 b = 0u; b < idx.off_size; ++b) {
            u8 byte = 0u;
            if (!read_u8(pos + b, byte)) return false;
            val = (val << 8u) | byte;
        }
        return val >= 1u;
    };
    u32 o0 = 0u, o1 = 0u;
    if (!read_off(i, o0) || !read_off(i + 1u, o1) || o1 < o0) return false;
    out_off = idx.data_start + (o0 - 1u);
    out_len = o1 - o0;
    return (as<usize>(out_off) + as<usize>(out_len) <= m_data.size());
}

bool FontFace::parse_cff_private_dict(u32 priv_off, u32 priv_size,
                                      CffFdInfo& out_fd) const noexcept {
    out_fd.private_offset = priv_off;
    out_fd.private_size = priv_size;
    out_fd.local_subrs = CffIndex{};
    if (priv_size == 0u || as<usize>(priv_off) + as<usize>(priv_size) > m_data.size()) {
        return true;
    }

    usize p = as<usize>(priv_off);
    const usize end = p + as<usize>(priv_size);
    StaticArray<i32, 48> stack{};
    usize sp = 0u;

    while (p < end) {
        u8 b0 = 0u;
        if (!read_u8(p++, b0)) break;
        if (b0 <= 21u) {
            u32 op = b0;
            if (b0 == 12u) {
                u8 b1 = 0u;
                if (!read_u8(p++, b1)) break;
                op = 0x0C00u | b1;
            }
            if (op == 19u && sp >= 1u) {
                const i32 rel = stack[sp - 1u];
                if (rel > 0) {
                    (void)parse_cff_index(as<usize>(priv_off) + as<usize>(rel), out_fd.local_subrs);
                }
            }
            sp = 0u;
        } else if (b0 == 28u) {
            i16 v = 0;
            if (!read_i16(p, v)) break;
            p += 2u;
            if (sp < stack.size()) stack[sp++] = v;
        } else if (b0 == 29u) {
            i32 v = 0;
            if (!read_i32(p, v)) break;
            p += 4u;
            if (sp < stack.size()) stack[sp++] = v;
        } else if (b0 == 30u) {
            while (p < end) {
                u8 nb = 0u;
                if (!read_u8(p++, nb)) break;
                if ((nb >> 4u) == 0x0Fu || (nb & 0x0Fu) == 0x0Fu) break;
            }
            if (sp < stack.size()) stack[sp++] = 0;
        } else if (b0 >= 32u && b0 <= 246u) {
            if (sp < stack.size()) stack[sp++] = as<i32>(b0) - 139;
        } else if (b0 >= 247u && b0 <= 250u) {
            u8 b1 = 0u;
            if (!read_u8(p++, b1)) break;
            if (sp < stack.size()) stack[sp++] = (as<i32>(b0) - 247) * 256 + as<i32>(b1) + 108;
        } else if (b0 >= 251u && b0 <= 254u) {
            u8 b1 = 0u;
            if (!read_u8(p++, b1)) break;
            if (sp < stack.size()) stack[sp++] = -(as<i32>(b0) - 251) * 256 - as<i32>(b1) - 108;
        }
    }
    return true;
}

bool FontFace::parse_cff(u32 offset, u32 length) {
    if (length < 4u) return false;
    m_cff_offset = offset;
    m_cff_length = length;

    u8 major = 0u, hdr_size = 0u;
    if (!read_u8(offset, major) || major != 1u || !read_u8(as<usize>(offset) + 2u, hdr_size) ||
        hdr_size < 4u) {
        return false;
    }

    CffIndex name_idx{}, top_dict_idx{}, string_idx{};
    if (!parse_cff_index(as<usize>(offset) + hdr_size, name_idx)) return false;
    if (!parse_cff_index(name_idx.end_offset, top_dict_idx) || top_dict_idx.count == 0u) {
        return false;
    }
    if (!parse_cff_index(top_dict_idx.end_offset, string_idx)) return false;
    if (!parse_cff_index(string_idx.end_offset, m_cff_global_subrs)) return false;

    u32 top_off = 0u, top_len = 0u;
    if (!get_cff_index_item(top_dict_idx, 0u, top_off, top_len)) return false;

    u32 char_strings_rel = 0u;
    u32 priv_size = 0u, priv_rel = 0u;
    u32 fd_array_rel = 0u, fd_select_rel = 0u;

    usize p = top_off;
    const usize end = as<usize>(top_off) + as<usize>(top_len);
    StaticArray<i32, 48> stack{};
    usize sp = 0u;

    while (p < end) {
        u8 b0 = 0u;
        if (!read_u8(p++, b0)) break;
        if (b0 <= 21u) {
            u32 op = b0;
            if (b0 == 12u) {
                u8 b1 = 0u;
                if (!read_u8(p++, b1)) break;
                op = 0x0C00u | b1;
            }
            if (op == 17u && sp >= 1u) {
                char_strings_rel = as<u32>(stack[sp - 1u]);
            } else if (op == 18u && sp >= 2u) {
                priv_size = as<u32>(stack[sp - 2u]);
                priv_rel = as<u32>(stack[sp - 1u]);
            } else if (op == 0x0C24u && sp >= 1u) {
                fd_array_rel = as<u32>(stack[sp - 1u]);
            } else if (op == 0x0C25u && sp >= 1u) {
                fd_select_rel = as<u32>(stack[sp - 1u]);
            }
            sp = 0u;
        } else if (b0 == 28u) {
            i16 v = 0;
            if (!read_i16(p, v)) break;
            p += 2u;
            if (sp < stack.size()) stack[sp++] = v;
        } else if (b0 == 29u) {
            i32 v = 0;
            if (!read_i32(p, v)) break;
            p += 4u;
            if (sp < stack.size()) stack[sp++] = v;
        } else if (b0 == 30u) {
            while (p < end) {
                u8 nb = 0u;
                if (!read_u8(p++, nb)) break;
                if ((nb >> 4u) == 0x0Fu || (nb & 0x0Fu) == 0x0Fu) break;
            }
            if (sp < stack.size()) stack[sp++] = 0;
        } else if (b0 >= 32u && b0 <= 246u) {
            if (sp < stack.size()) stack[sp++] = as<i32>(b0) - 139;
        } else if (b0 >= 247u && b0 <= 250u) {
            u8 b1 = 0u;
            if (!read_u8(p++, b1)) break;
            if (sp < stack.size()) stack[sp++] = (as<i32>(b0) - 247) * 256 + as<i32>(b1) + 108;
        } else if (b0 >= 251u && b0 <= 254u) {
            u8 b1 = 0u;
            if (!read_u8(p++, b1)) break;
            if (sp < stack.size()) stack[sp++] = -(as<i32>(b0) - 251) * 256 - as<i32>(b1) - 108;
        }
    }

    if (char_strings_rel == 0u) return false;
    if (!parse_cff_index(as<usize>(offset) + char_strings_rel, m_cff_char_strings) ||
        m_cff_char_strings.count == 0u) {
        return false;
    }

    if (priv_size > 0u && priv_rel > 0u) {
        (void)parse_cff_private_dict(offset + priv_rel, priv_size, m_cff_default_fd);
    }

    if (fd_array_rel > 0u && fd_select_rel > 0u) {
        m_cff_fd_select_offset = offset + fd_select_rel;
        CffIndex fd_idx{};
        if (parse_cff_index(as<usize>(offset) + fd_array_rel, fd_idx)) {
            m_cff_fd_array.resize(fd_idx.count);
            for (u32 i = 0u; i < fd_idx.count; ++i) {
                u32 f_off = 0u, f_len = 0u;
                if (!get_cff_index_item(fd_idx, i, f_off, f_len)) continue;
                usize fp = f_off;
                const usize fend = as<usize>(f_off) + as<usize>(f_len);
                usize fsp = 0u;
                u32 p_sz = 0u, p_rel = 0u;
                while (fp < fend) {
                    u8 b0 = 0u;
                    if (!read_u8(fp++, b0)) break;
                    if (b0 <= 21u) {
                        u32 op = b0;
                        if (b0 == 12u) {
                            u8 b1 = 0u;
                            if (!read_u8(fp++, b1)) break;
                            op = 0x0C00u | b1;
                        }
                        if (op == 18u && fsp >= 2u) {
                            p_sz = as<u32>(stack[fsp - 2u]);
                            p_rel = as<u32>(stack[fsp - 1u]);
                        }
                        fsp = 0u;
                    } else if (b0 == 28u) {
                        i16 v = 0;
                        if (!read_i16(fp, v)) break;
                        fp += 2u;
                        if (fsp < stack.size()) stack[fsp++] = v;
                    } else if (b0 == 29u) {
                        i32 v = 0;
                        if (!read_i32(fp, v)) break;
                        fp += 4u;
                        if (fsp < stack.size()) stack[fsp++] = v;
                    } else if (b0 == 30u) {
                        while (fp < fend) {
                            u8 nb = 0u;
                            if (!read_u8(fp++, nb)) break;
                            if ((nb >> 4u) == 0x0Fu || (nb & 0x0Fu) == 0x0Fu) break;
                        }
                        if (fsp < stack.size()) stack[fsp++] = 0;
                    } else if (b0 >= 32u && b0 <= 246u) {
                        if (fsp < stack.size()) stack[fsp++] = as<i32>(b0) - 139;
                    } else if (b0 >= 247u && b0 <= 250u) {
                        u8 b1 = 0u;
                        if (!read_u8(fp++, b1)) break;
                        if (fsp < stack.size()) {
                            stack[fsp++] = (as<i32>(b0) - 247) * 256 + as<i32>(b1) + 108;
                        }
                    } else if (b0 >= 251u && b0 <= 254u) {
                        u8 b1 = 0u;
                        if (!read_u8(fp++, b1)) break;
                        if (fsp < stack.size()) {
                            stack[fsp++] = -(as<i32>(b0) - 251) * 256 - as<i32>(b1) - 108;
                        }
                    }
                }
                if (p_sz > 0u && p_rel > 0u) {
                    (void)parse_cff_private_dict(offset + p_rel, p_sz, m_cff_fd_array[i]);
                }
            }
        }
    }

    return true;
}

bool FontFace::extract_cff_glyph_outline(u32 glyph_index, const Transform2D& xf, f32 flatness,
                                         OutlineBuilder& out) const {
    u32 cs_off = 0u, cs_len = 0u;
    if (!get_cff_index_item(m_cff_char_strings, glyph_index, cs_off, cs_len)) {
        return false;
    }

    const CffIndex* local_subrs = &m_cff_default_fd.local_subrs;
    if (m_cff_fd_select_offset != 0u && !m_cff_fd_array.empty()) {
        u8 fmt = 0u;
        if (read_u8(m_cff_fd_select_offset, fmt)) {
            u32 fd_idx = 0u;
            if (fmt == 0u) {
                u8 v = 0u;
                if (read_u8(as<usize>(m_cff_fd_select_offset) + 1u + glyph_index, v)) fd_idx = v;
            } else if (fmt == 3u) {
                u16 n_ranges = 0u;
                if (read_u16(as<usize>(m_cff_fd_select_offset) + 1u, n_ranges)) {
                    for (u16 r = 0u; r < n_ranges; ++r) {
                        const usize r_off =
                            as<usize>(m_cff_fd_select_offset) + 3u + as<usize>(r) * 3u;
                        u16 first = 0u, next_first = 0u;
                        u8 fd = 0u;
                        if (!read_u16(r_off, first) || !read_u8(r_off + 2u, fd) ||
                            !read_u16(r_off + 3u, next_first)) {
                            break;
                        }
                        if (glyph_index >= first && glyph_index < next_first) {
                            fd_idx = fd;
                            break;
                        }
                    }
                }
            }
            if (fd_idx < m_cff_fd_array.size()) {
                local_subrs = &m_cff_fd_array[fd_idx].local_subrs;
            }
        }
    }

    struct CallFrame {
        usize pos{0u};
        usize end{0u};
    };

    StaticArray<CallFrame, 12> call_stack{};
    usize call_depth = 0u;
    call_stack[call_depth++] = CallFrame{cs_off, as<usize>(cs_off) + as<usize>(cs_len)};

    StaticArray<f32, 64> stack{};
    usize sp = 0u;
    bool has_width = false;
    u32 stem_count = 0u;
    f32 cur_x = 0.0f;
    f32 cur_y = 0.0f;

    auto emit_move = [&](f32 fx, f32 fy) {
        const f32 py_up = xf.transform_y_up(fy);
        out.move_to(xf.transform_x(fx, py_up), -py_up);
    };
    auto emit_line = [&](f32 fx, f32 fy) {
        const f32 py_up = xf.transform_y_up(fy);
        out.line_to(xf.transform_x(fx, py_up), -py_up);
    };
    auto emit_cubic = [&](f32 x1, f32 y1, f32 x2, f32 y2, f32 x3, f32 y3) {
        const f32 py1 = xf.transform_y_up(y1);
        const f32 py2 = xf.transform_y_up(y2);
        const f32 py3 = xf.transform_y_up(y3);
        out.cubic_to(xf.transform_x(x1, py1), -py1, xf.transform_x(x2, py2), -py2,
                     xf.transform_x(x3, py3), -py3, flatness);
    };

    auto drop_leading_width = [&]() {
        if (sp > 0u) {
            for (usize i = 1u; i < sp; ++i) {
                stack[i - 1u] = stack[i];
            }
            --sp;
        }
        has_width = true;
    };

    u32 safety_steps = 0u;
    while (call_depth > 0u && safety_steps < 65536u) {
        ++safety_steps;
        CallFrame& frame = call_stack[call_depth - 1u];
        if (frame.pos >= frame.end) {
            --call_depth;
            continue;
        }

        u8 b0 = 0u;
        if (!read_u8(frame.pos++, b0)) break;

        if (b0 == 28u) {
            i16 v = 0;
            if (!read_i16(frame.pos, v)) break;
            frame.pos += 2u;
            if (sp < stack.size()) stack[sp++] = as<f32>(v);
            continue;
        }
        if (b0 >= 32u && b0 <= 246u) {
            if (sp < stack.size()) stack[sp++] = as<f32>(as<i32>(b0) - 139);
            continue;
        }
        if (b0 >= 247u && b0 <= 250u) {
            u8 b1 = 0u;
            if (!read_u8(frame.pos++, b1)) break;
            if (sp < stack.size()) {
                stack[sp++] = as<f32>((as<i32>(b0) - 247) * 256 + as<i32>(b1) + 108);
            }
            continue;
        }
        if (b0 >= 251u && b0 <= 254u) {
            u8 b1 = 0u;
            if (!read_u8(frame.pos++, b1)) break;
            if (sp < stack.size()) {
                stack[sp++] = as<f32>(-(as<i32>(b0) - 251) * 256 - as<i32>(b1) - 108);
            }
            continue;
        }
        if (b0 == 255u) {
            i32 v = 0;
            if (!read_i32(frame.pos, v)) break;
            frame.pos += 4u;
            if (sp < stack.size()) stack[sp++] = as<f32>(v) / 65536.0f;
            continue;
        }

        if (b0 == 1u || b0 == 3u || b0 == 18u || b0 == 23u) {
            if (!has_width && (sp & 1u) != 0u) drop_leading_width();
            has_width = true;
            stem_count += as<u32>(sp / 2u);
            sp = 0u;
        } else if (b0 == 19u || b0 == 20u) {
            if (!has_width && (sp & 1u) != 0u) drop_leading_width();
            has_width = true;
            stem_count += as<u32>(sp / 2u);
            sp = 0u;
            frame.pos += (as<usize>(stem_count) + 7u) / 8u;
        } else if (b0 == 21u) {
            if (!has_width && sp > 2u) drop_leading_width();
            has_width = true;
            if (sp >= 2u) {
                cur_x += stack[0];
                cur_y += stack[1];
                emit_move(cur_x, cur_y);
            }
            sp = 0u;
        } else if (b0 == 22u) {
            if (!has_width && sp > 1u) drop_leading_width();
            has_width = true;
            if (sp >= 1u) {
                cur_x += stack[0];
                emit_move(cur_x, cur_y);
            }
            sp = 0u;
        } else if (b0 == 4u) {
            if (!has_width && sp > 1u) drop_leading_width();
            has_width = true;
            if (sp >= 1u) {
                cur_y += stack[0];
                emit_move(cur_x, cur_y);
            }
            sp = 0u;
        } else if (b0 == 5u) {
            for (usize i = 0u; i + 1u < sp; i += 2u) {
                cur_x += stack[i];
                cur_y += stack[i + 1u];
                emit_line(cur_x, cur_y);
            }
            sp = 0u;
        } else if (b0 == 6u || b0 == 7u) {
            bool horiz = (b0 == 6u);
            for (usize i = 0u; i < sp; ++i) {
                if (horiz) cur_x += stack[i];
                else cur_y += stack[i];
                emit_line(cur_x, cur_y);
                horiz = !horiz;
            }
            sp = 0u;
        } else if (b0 == 8u) {
            for (usize i = 0u; i + 5u < sp; i += 6u) {
                const f32 x1 = cur_x + stack[i];
                const f32 y1 = cur_y + stack[i + 1u];
                const f32 x2 = x1 + stack[i + 2u];
                const f32 y2 = y1 + stack[i + 3u];
                const f32 x3 = x2 + stack[i + 4u];
                const f32 y3 = y2 + stack[i + 5u];
                emit_cubic(x1, y1, x2, y2, x3, y3);
                cur_x = x3;
                cur_y = y3;
            }
            sp = 0u;
        } else if (b0 == 24u) {
            usize i = 0u;
            for (; i + 7u < sp; i += 6u) {
                const f32 x1 = cur_x + stack[i];
                const f32 y1 = cur_y + stack[i + 1u];
                const f32 x2 = x1 + stack[i + 2u];
                const f32 y2 = y1 + stack[i + 3u];
                const f32 x3 = x2 + stack[i + 4u];
                const f32 y3 = y2 + stack[i + 5u];
                emit_cubic(x1, y1, x2, y2, x3, y3);
                cur_x = x3;
                cur_y = y3;
            }
            if (i + 1u < sp) {
                cur_x += stack[i];
                cur_y += stack[i + 1u];
                emit_line(cur_x, cur_y);
            }
            sp = 0u;
        } else if (b0 == 25u) {
            usize i = 0u;
            for (; i + 7u < sp; i += 2u) {
                cur_x += stack[i];
                cur_y += stack[i + 1u];
                emit_line(cur_x, cur_y);
            }
            if (i + 5u < sp) {
                const f32 x1 = cur_x + stack[i];
                const f32 y1 = cur_y + stack[i + 1u];
                const f32 x2 = x1 + stack[i + 2u];
                const f32 y2 = y1 + stack[i + 3u];
                const f32 x3 = x2 + stack[i + 4u];
                const f32 y3 = y2 + stack[i + 5u];
                emit_cubic(x1, y1, x2, y2, x3, y3);
                cur_x = x3;
                cur_y = y3;
            }
            sp = 0u;
        } else if (b0 == 26u) {
            usize i = 0u;
            f32 dx1 = 0.0f;
            if ((sp & 1u) != 0u && sp >= 1u) dx1 = stack[i++];
            for (; i + 3u < sp; i += 4u) {
                const f32 x1 = cur_x + dx1;
                const f32 y1 = cur_y + stack[i];
                const f32 x2 = x1 + stack[i + 1u];
                const f32 y2 = y1 + stack[i + 2u];
                const f32 x3 = x2;
                const f32 y3 = y2 + stack[i + 3u];
                emit_cubic(x1, y1, x2, y2, x3, y3);
                cur_x = x3;
                cur_y = y3;
                dx1 = 0.0f;
            }
            sp = 0u;
        } else if (b0 == 27u) {
            usize i = 0u;
            f32 dy1 = 0.0f;
            if ((sp & 1u) != 0u && sp >= 1u) dy1 = stack[i++];
            for (; i + 3u < sp; i += 4u) {
                const f32 x1 = cur_x + stack[i];
                const f32 y1 = cur_y + dy1;
                const f32 x2 = x1 + stack[i + 1u];
                const f32 y2 = y1 + stack[i + 2u];
                const f32 x3 = x2 + stack[i + 3u];
                const f32 y3 = y2;
                emit_cubic(x1, y1, x2, y2, x3, y3);
                cur_x = x3;
                cur_y = y3;
                dy1 = 0.0f;
            }
            sp = 0u;
        } else if (b0 == 30u || b0 == 31u) {
            bool vert_first = (b0 == 30u);
            usize i = 0u;
            while (i + 3u < sp) {
                const usize rem = sp - i;
                const f32 extra = (rem == 5u) ? stack[i + 4u] : 0.0f;
                f32 x1 = cur_x, y1 = cur_y, x2 = 0.0f, y2 = 0.0f, x3 = 0.0f, y3 = 0.0f;
                if (vert_first) {
                    y1 += stack[i];
                    x2 = x1 + stack[i + 1u];
                    y2 = y1 + stack[i + 2u];
                    x3 = x2 + stack[i + 3u];
                    y3 = y2 + extra;
                } else {
                    x1 += stack[i];
                    x2 = x1 + stack[i + 1u];
                    y2 = y1 + stack[i + 2u];
                    x3 = x2 + extra;
                    y3 = y2 + stack[i + 3u];
                }
                emit_cubic(x1, y1, x2, y2, x3, y3);
                cur_x = x3;
                cur_y = y3;
                i += (rem == 5u) ? 5u : 4u;
                vert_first = !vert_first;
            }
            sp = 0u;
        } else if (b0 == 10u || b0 == 29u) {
            if (sp >= 1u && call_depth < call_stack.size()) {
                const CffIndex& tbl = (b0 == 10u) ? *local_subrs : m_cff_global_subrs;
                const i32 idx = round_i32(stack[--sp]) + cff_subr_bias(tbl.count);
                if (idx >= 0 && as<u32>(idx) < tbl.count) {
                    u32 s_off = 0u, s_len = 0u;
                    if (get_cff_index_item(tbl, as<u32>(idx), s_off, s_len)) {
                        call_stack[call_depth++] =
                            CallFrame{s_off, as<usize>(s_off) + as<usize>(s_len)};
                    }
                }
            }
        } else if (b0 == 11u) {
            if (call_depth > 0u) --call_depth;
        } else if (b0 == 14u) {
            out.close_contour();
            break;
        } else if (b0 == 12u) {
            u8 b1 = 0u;
            if (!read_u8(frame.pos++, b1)) break;
            if (b1 == 34u && sp >= 7u) {
                const f32 x1 = cur_x + stack[0], y1 = cur_y;
                const f32 x2 = x1 + stack[1], y2 = y1 + stack[2];
                const f32 x3 = x2 + stack[3], y3 = y2;
                const f32 x4 = x3 + stack[4], y4 = y3;
                const f32 x5 = x4 + stack[5], y5 = cur_y;
                const f32 x6 = x5 + stack[6], y6 = cur_y;
                emit_cubic(x1, y1, x2, y2, x3, y3);
                emit_cubic(x4, y4, x5, y5, x6, y6);
                cur_x = x6;
                cur_y = y6;
                sp = 0u;
            } else if (b1 == 35u && sp >= 13u) {
                const f32 x1 = cur_x + stack[0], y1 = cur_y + stack[1];
                const f32 x2 = x1 + stack[2], y2 = y1 + stack[3];
                const f32 x3 = x2 + stack[4], y3 = y2 + stack[5];
                const f32 x4 = x3 + stack[6], y4 = y3 + stack[7];
                const f32 x5 = x4 + stack[8], y5 = y4 + stack[9];
                const f32 x6 = x5 + stack[10], y6 = y5 + stack[11];
                emit_cubic(x1, y1, x2, y2, x3, y3);
                emit_cubic(x4, y4, x5, y5, x6, y6);
                cur_x = x6;
                cur_y = y6;
                sp = 0u;
            } else if (b1 == 36u && sp >= 9u) {
                const f32 x1 = cur_x + stack[0], y1 = cur_y + stack[1];
                const f32 x2 = x1 + stack[2], y2 = y1 + stack[3];
                const f32 x3 = x2 + stack[4], y3 = y2;
                const f32 x4 = x3 + stack[5], y4 = y3;
                const f32 x5 = x4 + stack[6], y5 = y4 + stack[7];
                const f32 x6 = x5 + stack[8], y6 = cur_y;
                emit_cubic(x1, y1, x2, y2, x3, y3);
                emit_cubic(x4, y4, x5, y5, x6, y6);
                cur_x = x6;
                cur_y = y6;
                sp = 0u;
            } else if (b1 == 37u && sp >= 11u) {
                const f32 x1 = cur_x + stack[0], y1 = cur_y + stack[1];
                const f32 x2 = x1 + stack[2], y2 = y1 + stack[3];
                const f32 x3 = x2 + stack[4], y3 = y2 + stack[5];
                const f32 x4 = x3 + stack[6], y4 = y3 + stack[7];
                const f32 x5 = x4 + stack[8], y5 = y4 + stack[9];
                const f32 dx = x5 - cur_x;
                const f32 dy = y5 - cur_y;
                const f32 x6 = (abs(dx) > abs(dy)) ? (x5 + stack[10]) : cur_x;
                const f32 y6 = (abs(dx) > abs(dy)) ? cur_y : (y5 + stack[10]);
                emit_cubic(x1, y1, x2, y2, x3, y3);
                emit_cubic(x4, y4, x5, y5, x6, y6);
                cur_x = x6;
                cur_y = y6;
                sp = 0u;
            } else {
                sp = 0u;
            }
        } else {
            sp = 0u;
        }
    }

    out.close_contour();
    return true;
}

void FontFace::compute_glyph_units_bbox(u32 glyph_index, i16& out_y_min, i16& out_y_max) const {
    out_y_min = 0;
    out_y_max = 0;
    if (!m_is_cff) {
        u32 g_off = 0u, g_len = 0u;
        if (get_glyph_byte_range(glyph_index, g_off, g_len) && g_len >= 10u) {
            (void)read_i16(as<usize>(g_off) + 4u, out_y_min);
            (void)read_i16(as<usize>(g_off) + 8u, out_y_max);
        }
        return;
    }

    Transform2D xf{};
    xf.scale_x = 1.0f;
    xf.hint.enabled = false;
    xf.hint.scale = 1.0f;
    ArenaTemp tmp_arena = get_scratch(m_alloc);
    Array<RasterScratch::Segment> segs(tmp_arena.allocator());
    OutlineBuilder ob{};
    ob.segments = &segs;
    if (extract_cff_glyph_outline(glyph_index, xf, 2.0f, ob) && !segs.empty()) {
        f32 min_y = 1.0e9f;
        f32 max_y = -1.0e9f;
        for (usize i = 0u; i < segs.size(); ++i) {
            const f32 y0 = -segs[i].y0;
            const f32 y1 = -segs[i].y1;
            min_y = min(min_y, min(y0, y1));
            max_y = max(max_y, max(y0, y1));
        }
        out_y_min = as<i16>(round_i32(min_y));
        out_y_max = as<i16>(round_i32(max_y));
    }
}

FontFace::Transform2D FontFace::make_transform(f32 font_size_px,
                                               const RasterOptions& opts) const noexcept {
    const f32 scale = font_size_px / as<f32>(m_units_per_em);
    const f32 x_mul = opts.subpixel ? 3.0f : 1.0f;
    // In LCD 3x mode, align phases directly to the physical 1/3-pixel subpixel grid (0, 1, 2 subpixels).
    // In Grayscale mode, use 1/4-pixel phases (0.00, 0.25, 0.50, 0.75 px).
    const f32 phase_px = (opts.hinting != Hinting::Normal)
                             ? (opts.subpixel ? (as<f32>(opts.subpixel_phase % 3u) / 3.0f)
                                              : (as<f32>(opts.subpixel_phase & 0x03u) * 0.25f))
                             : 0.0f;

    Transform2D xf{};
    xf.scale_x = scale * x_mul;
    xf.italic_shear = opts.synthetic_italic ? (0.18f * x_mul) : 0.0f;
    xf.shift_x = phase_px * x_mul;
    if (opts.synthetic_bold && !m_is_cff && m_units_per_em > 0u) {
        const f32 em = as<f32>(m_units_per_em);
        xf.embolden_x = em * 0.020f;
        xf.embolden_y = em * 0.014f;
    }
    xf.hint.scale = scale;
    xf.hint.x_mul = x_mul;
    xf.hint.enabled =
        (opts.hinting != Hinting::None) && (m_x_height > 0) && (m_cap_height > m_x_height);
    xf.hint.snap_stems = xf.hint.enabled && (font_size_px <= 32.0f);
    xf.hint.snap_vertical_stems = xf.hint.enabled && (opts.hinting == Hinting::Normal) &&
                                  !opts.synthetic_italic && !m_is_italic && (font_size_px <= 15.5f);
    if (xf.hint.enabled) {
        const f32 bold_top_boost = 2.0f * xf.embolden_y;
        xf.hint.descender_units = as<f32>(m_descender_blue);
        xf.hint.x_height_units = as<f32>(m_x_height) + bold_top_boost;
        xf.hint.cap_height_units = as<f32>(m_cap_height) + bold_top_boost;
        const f32 xh_raw = xf.hint.x_height_units * scale;
        const f32 ch_raw = xf.hint.cap_height_units * scale;
        const f32 min_upper_px = max(1.0f, round(ch_raw - xh_raw));
        xf.hint.descender_px =
            (m_descender_blue < 0) ? -max(1.0f, round(-xf.hint.descender_units * scale)) : 0.0f;
        xf.hint.x_height_px = max(1.0f, round(xh_raw));
        xf.hint.cap_height_px = max(xf.hint.x_height_px + min_upper_px, round(ch_raw));
        xf.hint.overshoot_clamp_units = 0.0f;
    }
    return xf;
}

// ==============================================================================
// Vector Outline Extraction API
// ==============================================================================

Error FontFace::extract_outline(u32 glyph_index, f32 font_size_px, const RasterOptions& opts,
                                const OutlineSink& sink, RasterScratch* scratch) const {
    if (!m_valid || !(font_size_px > 0.0f) || m_units_per_em == 0u ||
        glyph_index >= m_num_glyphs) {
        return Error{ErrorCode::InvalidArgument};
    }

    ArenaTemp tmp_arena = get_scratch(m_alloc);
    RasterScratch local_scratch(scratch ? nullptr : tmp_arena.allocator());
    RasterScratch& sc = scratch ? *scratch : local_scratch;

    RasterOptions vec_opts = opts;
    vec_opts.subpixel = false; // Vector outlines are always emitted in 1x pixel space
    Transform2D xf = make_transform(font_size_px, vec_opts);
    if (m_is_cff && xf.hint.enabled && m_units_per_em > 0u) {
        i16 cy0 = 0, cy1 = 0;
        compute_glyph_units_bbox(glyph_index, cy0, cy1);
        xf.hint.use_x_height = bbox_top_uses_x_height(
            as<f32>(cy1), xf.hint.x_height_units, xf.hint.cap_height_units,
            as<f32>(m_units_per_em));
    }

    OutlineBuilder ob{};
    ob.sink = &sink;
    const bool ok =
        m_is_cff ? extract_cff_glyph_outline(glyph_index, xf, 0.14f, ob)
                 : extract_ttf_glyph_outline(glyph_index, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, xf,
                                             0.14f, 0u, ob, sc);
    if (!ok) {
        return Error{ErrorCode::InvalidData};
    }
    return Error::ok();
}

// ==============================================================================
// Top-Level Glyph Rasterization (Grayscale & 5-Tap LCD Subpixel, Zero-Alloc Hot Path)
// ==============================================================================

Error FontFace::rasterize(u32 glyph_index, f32 font_size_px, const RasterOptions& opts,
                          GlyphBitmap& out, RasterScratch* scratch) const {
    if (out.pixels.capacity() == 0u && out.pixels.allocator() == default_allocator() &&
        m_alloc != nullptr) {
        out.pixels = Array<u8>(m_alloc);
    } else {
        out.pixels.clear();
    }
    out.width = 0u;
    out.height = 0u;
    out.stride_bytes = 0u;
    out.bearing_x = 0;
    out.bearing_y = 0;
    out.advance_px = 0.0f;
    out.is_subpixel = opts.subpixel;
    out.empty = true;

    if (!m_valid || !(font_size_px > 0.0f) || m_units_per_em == 0u ||
        glyph_index >= m_num_glyphs) {
        return Error{ErrorCode::InvalidArgument};
    }

    ArenaTemp tmp_arena = get_scratch(out.pixels.allocator());
    RasterScratch local_scratch(scratch ? nullptr : tmp_arena.allocator());
    RasterScratch& sc = scratch ? *scratch : local_scratch;
    sc.segments.clear();

    const f32 scale = font_size_px / as<f32>(m_units_per_em);
    f32 adv_px = advance_width_px(glyph_index, font_size_px, opts.hinting, opts.synthetic_bold);

    const f32 x_mul = opts.subpixel ? 3.0f : 1.0f;
    Transform2D xf = make_transform(font_size_px, opts);
    if (m_is_cff && xf.hint.enabled && m_units_per_em > 0u) {
        i16 cy0 = 0, cy1 = 0;
        compute_glyph_units_bbox(glyph_index, cy0, cy1);
        xf.hint.use_x_height = bbox_top_uses_x_height(
            as<f32>(cy1), xf.hint.x_height_units, xf.hint.cap_height_units,
            as<f32>(m_units_per_em));
    }

    OutlineBuilder ob{};
    ob.segments = &sc.segments;
    const f32 flatness = opts.subpixel ? 0.12f : 0.14f;
    const bool ok =
        m_is_cff ? extract_cff_glyph_outline(glyph_index, xf, flatness, ob)
                 : extract_ttf_glyph_outline(glyph_index, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, xf,
                                             flatness, 0u, ob, sc);
    if (!ok) {
        return Error{ErrorCode::InvalidData};
    }

    // If variable TTF has no `HVAR`, fold phantom point advance delta from `gvar` into `adv_px`
    if (!m_is_cff && m_has_active_variation && m_hvar_ivs_offset == 0u && m_gvar_offset != 0u &&
        sc.var_delta_x.size() >= 4u) {
        const usize n = sc.var_delta_x.size();
        const f32 phantom_adv_delta = sc.var_delta_x[n - 3u] - sc.var_delta_x[n - 4u];
        if (abs(phantom_adv_delta) > 1.0e-4f) {
            const f32 base_adv_units =
                as<f32>(advance_width_units(glyph_index)) + phantom_adv_delta;
            adv_px = max(0.0f, base_adv_units * scale);
            if (opts.hinting == Hinting::Normal) adv_px = round(adv_px);
            if (opts.synthetic_bold) {
                if (!m_is_cff) {
                    adv_px += font_size_px * 0.042f;
                } else {
                    adv_px += clamp(font_size_px / 22.0f, 0.45f, 2.2f) * 0.85f;
                }
            }
        }
    }
    out.advance_px = adv_px;

    if (sc.segments.empty()) {
        return Error::ok();
    }

    f32 min_x = 1.0e9f, max_x = -1.0e9f;
    f32 min_y = 1.0e9f, max_y = -1.0e9f;
    for (usize i = 0u; i < sc.segments.size(); ++i) {
        const auto& s = sc.segments[i];
        min_x = min(min_x, min(s.x0, s.x1));
        max_x = max(max_x, max(s.x0, s.x1));
        min_y = min(min_y, min(s.y0, s.y1));
        max_y = max(max_y, max(s.y0, s.y1));
    }

    if (max_x <= min_x || max_y <= min_y) {
        return Error::ok();
    }

    const bool bitmap_bold = opts.synthetic_bold && m_is_cff;
    const f32 bold_radius_px = bitmap_bold ? clamp(font_size_px / 22.0f, 0.45f, 2.2f) : 0.0f;
    const f32 bold_radius_y =
        bitmap_bold ? clamp((font_size_px - 22.0f) / 60.0f, 0.0f, 0.75f) : 0.0f;
    const f32 bold_pad_right = bold_radius_px * x_mul;
    const f32 bold_pad_top = bold_radius_y;
    const f32 lcd_pad = opts.subpixel ? 2.0f : 0.0f;

    i32 min_pix_x = 0, max_pix_x = 0;
    if (opts.subpixel) {
        min_pix_x = floor_i32((min_x - lcd_pad) / 3.0f);
        max_pix_x = ceil_i32((max_x + bold_pad_right + lcd_pad) / 3.0f);
    } else {
        min_pix_x = floor_i32(min_x);
        max_pix_x = ceil_i32(max_x + bold_pad_right);
    }
    const i32 min_pix_y = floor_i32(min_y - bold_pad_top);
    const i32 max_pix_y = ceil_i32(max_y);

    const i32 pixel_w = max_pix_x - min_pix_x;
    const i32 pixel_h = max_pix_y - min_pix_y;
    if (pixel_w <= 0 || pixel_h <= 0 || pixel_w > 1024 || pixel_h > 1024) {
        return Error::ok();
    }

    const u32 buf_w = as<u32>(pixel_w) * (opts.subpixel ? 3u : 1u);
    const u32 buf_h = as<u32>(pixel_h);
    const u32 delta_stride = buf_w + 1u;

    const usize delta_count = as<usize>(delta_stride) * as<usize>(buf_h);
    sc.delta_buf.assign(delta_count, 0.0f);
    const f32 origin_x = as<f32>(min_pix_x) * x_mul;
    const f32 origin_y = as<f32>(min_pix_y);

    for (usize i = 0u; i < sc.segments.size(); ++i) {
        const auto& s = sc.segments[i];
        rasterize_edge(sc.delta_buf.data(), buf_w, buf_h, delta_stride, s.x0 - origin_x,
                       s.y0 - origin_y, s.x1 - origin_x, s.y1 - origin_y);
    }

    const usize cov_count = as<usize>(buf_w) * as<usize>(buf_h);
    sc.coverage_buf.resize(cov_count);
    for (u32 y = 0u; y < buf_h; ++y) {
        const f32* d_row = sc.delta_buf.data() + as<usize>(y) * as<usize>(delta_stride);
        f32* c_row = sc.coverage_buf.data() + as<usize>(y) * as<usize>(buf_w);
        f32 acc = 0.0f;
        for (u32 x = 0u; x < buf_w; ++x) {
            acc += d_row[x];
            c_row[x] = clamp(abs(acc), 0.0f, 1.0f);
        }
    }

    if (bitmap_bold) {
        apply_synthetic_bold_dilation(sc.coverage_buf, sc.bold_row_scratch, buf_w, buf_h,
                                      bold_radius_px * x_mul, bold_radius_y);
    }

    const u32 row_bytes = opts.subpixel ? (as<u32>(pixel_w) * 3u) : as<u32>(pixel_w);
    out.width = as<u16>(pixel_w);
    out.height = as<u16>(pixel_h);
    out.stride_bytes = as<u16>(row_bytes);
    out.bearing_x = as<i16>(min_pix_x);
    out.bearing_y = as<i16>(-min_pix_y);
    out.is_subpixel = opts.subpixel;
    out.empty = false;
    out.pixels.resize(as<usize>(row_bytes) * as<usize>(buf_h));

    if (opts.subpixel) {
        // FreeType FT_LCD_FILTER_DEFAULT (Gibson 5-tap balanced FIR) + DirectWrite ClearType
        // intra-pixel chroma softening to prevent orange/cyan fringes on dark UIs and colored code
        // while preserving 3x horizontal subpixel positioning clarity.
        static constexpr f32 kW0 = 8.0f / 256.0f;
        static constexpr f32 kW1 = 77.0f / 256.0f;
        static constexpr f32 kW2 = 86.0f / 256.0f;
        static constexpr f32 kChromaKeep = 0.62f;
        static constexpr f32 kChromaBlend = 1.0f - kChromaKeep;

        for (u32 y = 0u; y < buf_h; ++y) {
            const f32* src = sc.coverage_buf.data() + as<usize>(y) * as<usize>(buf_w);
            u8* dst = out.pixels.data() + as<usize>(y) * as<usize>(row_bytes);
            for (u32 px = 0u; px < as<u32>(pixel_w); ++px) {
                StaticArray<f32, 3> rgb{};
                for (u32 c = 0u; c < 3u; ++c) {
                    const u32 x = px * 3u + c;
                    const f32 s_m2 = (x >= 2u) ? src[x - 2u] : 0.0f;
                    const f32 s_m1 = (x >= 1u) ? src[x - 1u] : 0.0f;
                    const f32 s0 = src[x];
                    const f32 s_p1 = (x + 1u < buf_w) ? src[x + 1u] : 0.0f;
                    const f32 s_p2 = (x + 2u < buf_w) ? src[x + 2u] : 0.0f;
                    rgb[c] = kW0 * s_m2 + kW1 * s_m1 + kW2 * s0 + kW1 * s_p1 + kW0 * s_p2;
                }
                const f32 avg = (rgb[0] + rgb[1] + rgb[2]) * (1.0f / 3.0f);
                for (u32 c = 0u; c < 3u; ++c) {
                    const f32 soft = rgb[c] * kChromaKeep + avg * kChromaBlend;
                    dst[px * 3u + c] = as<u8>(clamp(round_i32(soft * 255.0f), 0, 255));
                }
            }
        }
    } else {
        for (usize i = 0u; i < cov_count; ++i) {
            out.pixels[i] = as<u8>(clamp(round_i32(sc.coverage_buf[i] * 255.0f), 0, 255));
        }
    }

    return Error::ok();
}

Result<GlyphBitmap> FontFace::rasterize(u32 glyph_index, f32 font_size_px,
                                        const RasterOptions& opts, RasterScratch* scratch,
                                        Allocator* alloc) const {
    GlyphBitmap bm(alloc ? alloc : m_alloc);
    KEEL_TRY(rasterize(glyph_index, font_size_px, opts, bm, scratch));
    return bm;
}

} // namespace keel::font
