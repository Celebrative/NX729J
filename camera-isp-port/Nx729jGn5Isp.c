#include "Nx729jGn5Isp.h"
#include <math.h>
#include <stdlib.h>
#include "Gn5Daylight.inc"

typedef struct {
    const NxGn5Raw *frame;
    float ratio;
    NxGn5Shift shift;
} View;

static float clamp01(float x)
{
    return fminf(1, fmaxf(0, x));
}

static float sample(const NxGn5Raw *f, int x, int y)
{
    const uint8_t *p = f->raw + (size_t)y * f->stride + (size_t)(x / 4) * 5;
    int lane = x & 3;
    int raw = 4 * p[lane] + ((p[4] >> (2 * lane)) & 3);
    return (float)(raw - 64); /* sensor black, not the scaled ISP BLS offset */
}

/* Robust sparse green-channel registration. Restrict shifts to the same
 * CFA phase. Prefer zero on flat or completely saturated scenes. */
static NxGn5Shift align_view(const NxGn5Raw *ref, View v, int w, int h)
{
    NxGn5Shift best = {0, 0};
    float score = INFINITY;
    int sx = 2 * (1 + w / 128), sy = 2 * (1 + h / 96);
    for (int dy = -12; dy <= 12; dy += 2) {
        for (int dx = -12; dx <= 12; dx += 2) {
            float cost = 0;
            unsigned n = 0;
            for (int y = 12; y < h - 12; y += sy) {
                for (int x = 12; x < w - 12; x += sx) {
                    float a = sample(ref, x, y);
                    float b = sample(v.frame, x + dx, y + dy);
                    cost += fminf(48, fabsf(fminf(a*v.ratio, 959) - b) / v.ratio);
                    ++n;
                }
            }
            if (!n) return best;
            cost = cost / (float)n + 0.02f * (float)(abs(dx) + abs(dy));
            if (cost < score) {
                score = cost;
                best = (NxGn5Shift){dx, dy};
            }
        }
    }
    return best;
}

static float merge(const View *v, unsigned count, int x, int y, int w, int h)
{
    float ref = sample(v[0].frame, x, y);
    float sum = ref, weight = 1;
    for (unsigned i = 1; i < count; ++i) {
        int u = x + v[i].shift.dx, t = y + v[i].shift.dy;
        if (u < 0 || u >= w || t < 0 || t >= h) continue;
        float b = sample(v[i].frame, u, t);
        float normalized = b / v[i].ratio;
        /* Discard clipping and motion outliers; feather near both limits. */
        float confidence = clamp01((948 - b)/64) *
            clamp01(2 - fabsf(normalized - ref)/(10 + 0.045f*fmaxf(ref, 0)));
        float contribution = confidence * fminf(v[i].ratio, 4);
        sum += contribution * normalized;
        weight += contribution;
    }
    /* Retain the reference's fine grain even in a long, stationary burst. */
    return fmaxf(0, 0.40f*ref + 0.60f*sum/weight) / 959;
}

static float shading(int x, int y, int w, int h)
{
    /* Candidate vendor mesh order R, Gr, Gb, B. */
    static const int channel[] = {1, 0, 3, 2};
    float u = (float)x * 16 / (float)(w-1), v = (float)y * 12 / (float)(h-1);
    int i = u >= 16 ? 15 : (int)u, j = v >= 12 ? 11 : (int)v;
    const float *p = gn5_mesh + channel[(y&1)*2 + (x&1)] * 221 + j*17 + i;
    u -= (float)i;
    v -= (float)j;
    return (1-v)*((1-u)*p[0] + u*p[1]) + v*((1-u)*p[17] + u*p[18]);
}

static float tone(float value)
{
    float index = clamp01(value) * 256;
    unsigned i = (unsigned)index;
    if (i == 256) return 1;
    return gn5_gamma[i] + (index - (float)i)*(gn5_gamma[i+1] - gn5_gamma[i]);
}

static uint8_t quantize(float value)
{
    return (uint8_t)(255 * clamp01(value) + 0.5f);
}

static int fits(size_t size, size_t stride, size_t width, size_t height)
{
    return stride >= width && size / stride >= height;
}

static int render(const NxGn5Raw *frames, unsigned count, unsigned width, unsigned height,
                  NxGn5Plane luma, NxGn5Plane chroma, NxGn5Shift *shifts,
                  float red_gain, float blue_gain)
{
    if (!frames || !count || count > NX_CAM_RING_SLOTS || !width || width > 8160 ||
        !height || height > 6120 || width % 4 || height % 2 || !luma.data || !chroma.data ||
        !fits(luma.size, luma.stride, width, height) ||
        !fits(chroma.size, chroma.stride, width, height/2)) return -1;
    int w = (int)width, h = (int)height;
    View v[NX_CAM_RING_SLOTS];
    for (unsigned i = 0; i < count; ++i) {
        const NxGn5Raw *f = &frames[i];
        if (!f->raw || !fits(f->size, f->stride, width*5/4, height) ||
            !f->lines || f->lines > 65535 || f->gain32 < 32 || f->gain32 > 2048) return -1;
        float ratio = (float)(f->lines*f->gain32) / (float)(frames->lines*frames->gain32);
        if (ratio < 1 || ratio > 16) return -1;
        v[i] = (View){f, ratio, {0, 0}};
        if (i) v[i].shift = align_view(frames, v[i], w, h);
        if (shifts) shifts[i] = v[i].shift;
    }
    /* Three Bayer rows plus a line of Cb/Cr sums. No float frame allocation. */
    float *rows = malloc(4 * width * sizeof(float));
    unsigned char *clip = calloc(3 * width, 1);
    if (!rows || !clip) { free(rows); free(clip); return -2; }
    float *uv = rows + 3*w;
    for (int next = 0; next <= h; ++next) {
        if (next < h) {
            float *row = rows + (next%3)*w;
            unsigned char *flags = clip + (next%3)*w;
            for (int x = 0; x < w; ++x) {
                float raw = merge(v, count, x, next, w, h);
                /* Track sensor clipping before lens-shading gains, which are
                 * 1.0..3.4x and would otherwise make normal lit pixels look
                 * clipped. Raw green clips long before white-balanced red and
                 * blue for neutral highlights, so post-WB R/B exceed G and
                 * the old shared shoulder turned blown highlights magenta. */
                float near = clamp01((raw - 0.94f) * 20.0f);
                flags[x] = (unsigned char)(near * 255.0f + 0.5f);
                row[x] = raw * shading(x, next, w, h);
            }
        }
        if (!next) continue;
        int y = next-1;
        const float *a = rows + ((y ? y-1 : 1)%3)*w;
        const float *b = rows + (y%3)*w;
        const float *c = rows + ((next < h ? next : h-2)%3)*w;
        const unsigned char *fa = clip + ((y ? y-1 : 1)%3)*w;
        const unsigned char *fb = clip + (y%3)*w;
        const unsigned char *fc = clip + ((next < h ? next : h-2)%3)*w;
        for (int x = 0; x < w; ++x) {
            int left = x ? x-1 : 1, right = x+1 < w ? x+1 : w-2;
            float horizontal = (b[left]+b[right])*0.5f, vertical = (a[x]+c[x])*0.5f;
            float diag = (a[left]+a[right]+c[left]+c[right])*0.25f;
            float hclip = (fb[left]+fb[right])*0.5f;
            float vclip = (fa[x]+fc[x])*0.5f;
            float dclip = (fa[left]+fa[right]+fc[left]+fc[right])*0.25f;
            float r, g, blue, rclip, gclip, bclip;
            if ((x^y)&1) {
                r = (y&1) ? diag : b[x];
                blue = (y&1) ? b[x] : diag;
                rclip = (y&1) ? dclip : fb[x];
                bclip = (y&1) ? fb[x] : dclip;
                g = (horizontal+vertical)*0.5f;
                gclip = (hclip+vclip)*0.5f;
            } else {
                r = (y&1) ? vertical : horizontal;
                blue = (y&1) ? horizontal : vertical;
                rclip = (y&1) ? vclip : hclip;
                bclip = (y&1) ? hclip : vclip;
                g = b[x];
                gclip = fb[x];
            }
            r *= red_gain;
            blue *= blue_gain;
            /* A clipped sensor channel loses its true level before white
             * balance. As any contributing site approaches full scale, pull
             * the WB-expanded triplet toward its luminance instead of letting
             * the CCM clip red/blue around a capped green into pink. */
            float desat = fmaxf(rclip, fmaxf(gclip, bclip)) * (1.0f / 255.0f);
            if (desat > 0) {
                float ylin = 0.2126f*r + 0.7152f*g + 0.0722f*blue;
                r += (ylin - r)*desat;
                g += (ylin - g)*desat;
                blue += (ylin - blue)*desat;
            }
            /* Shared shoulder preserves hue; lift dark neighborhoods for HDR. */
            float peak = fmaxf(g, fmaxf(r, blue));
            float lift = count > 1 ? 1 + 0.8f/(1 + 12*g) : 1;
            float scale = lift / (1 + fmaxf(0, peak*lift - 0.7f));
            float rgb[3];
            for (int k = 0; k < 3; ++k) {
                const float *m = gn5_cc + 3*k;
                rgb[k] = tone(scale*(m[0]*r + m[1]*g + m[2]*blue));
            }
            float l = 0.2126f*rgb[0] + 0.7152f*rgb[1] + 0.0722f*rgb[2];
            luma.data[(size_t)y*luma.stride + (unsigned)x] = quantize(l);
            int k = x & ~1;
            if (!(x&1) && !(y&1)) uv[k] = uv[k+1] = 0;
            uv[k] += (rgb[2]-l)/1.8556f;
            uv[k+1] += (rgb[0]-l)/1.5748f;
            if ((x&1) && (y&1)) {
                uint8_t *p = chroma.data + (size_t)(y/2)*chroma.stride + k;
                p[0] = quantize(0.5f + uv[k]*0.25f);
                p[1] = quantize(0.5f + uv[k+1]*0.25f);
            }
        }
    }
    free(clip);
    free(rows);
    return 0;
}

int nx_gn5_render(const NxGn5Raw *frames, unsigned count, unsigned width, unsigned height,
                  NxGn5Plane luma, NxGn5Plane chroma, NxGn5Shift *shifts)
{
    return render(frames,count,width,height,luma,chroma,shifts,gn5_wb[0],gn5_wb[2]);
}

int nx_gn5_render_wb(const NxGn5Raw *frames, unsigned count, unsigned width, unsigned height,
                     NxGn5Plane luma, NxGn5Plane chroma, NxGn5Shift *shifts,
                     unsigned red, unsigned blue)
{
    if (red<512 || red>4096 || blue<512 || blue>4096) return -1;
    return render(frames,count,width,height,luma,chroma,shifts,(float)red/1024,(float)blue/1024);
}
