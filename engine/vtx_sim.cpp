#include "vtx_sim.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

namespace {

const float PI_F = 3.14159265358979323846f;
const float TWO_PI_F = 6.28318530717958647692f;

struct ComplexF {
    float re;
    float im;
};

struct FastRng {
    uint32_t s[4];

    explicit FastRng(uint32_t seed = 0x12345678u) {
        uint32_t x = seed + 0x9e3779b9u;
        for (int i = 0; i < 4; ++i) {
            x ^= x >> 16;
            x *= 0x7feb352du;
            x ^= x >> 15;
            x *= 0x846ca68bu;
            x ^= x >> 16;
            s[i] = x ? x : (0x6d2b79f5u + static_cast<uint32_t>(i));
        }
    }

    inline uint32_t next_u32() {
        uint32_t result = s[0] + s[3];
        uint32_t t = s[1] << 9;
        s[2] ^= s[0];
        s[3] ^= s[1];
        s[1] ^= s[2];
        s[0] ^= s[3];
        s[2] ^= t;
        s[3] = (s[3] << 11) | (s[3] >> 21);
        return result;
    }

    inline float next_uniform() {
        return (static_cast<float>(next_u32() >> 8) + 0.5f) * (1.0f / 16777216.0f);
    }

    // approx gaussian noise
    inline float next_normal_fast() {
        float u = next_uniform() + next_uniform() + next_uniform() + next_uniform() - 2.0f;
        return u * 1.7320508f;
    }
};

struct SinCosLut {
    static const int kSize = 4096;
    static const int kMask = kSize - 1;
    float sin_tbl[kSize + 1];

    SinCosLut() {
        for (int i = 0; i <= kSize; ++i)
            sin_tbl[i] = sinf(TWO_PI_F * static_cast<float>(i) / static_cast<float>(kSize));
    }

    inline void sincos(float phase_rad, float& out_cos, float& out_sin) const {
        float x = phase_rad * (static_cast<float>(kSize) / TWO_PI_F);
        float fx = floorf(x);
        float frac = x - fx;
        int i0 = static_cast<int>(fx) & kMask;
        int q0 = (i0 + (kSize / 4)) & kMask;
        out_sin = sin_tbl[i0] + frac * (sin_tbl[i0 + 1] - sin_tbl[i0]);
        out_cos = sin_tbl[q0] + frac * (sin_tbl[q0 + 1] - sin_tbl[q0]);
    }
};

static const SinCosLut g_sincos_lut;

inline float fast_atan2f(float y, float x) {
    float abs_y = fabsf(y) + 1e-12f;
    float r, angle;
    if (x >= 0.0f) {
        r = (x - abs_y) / (x + abs_y);
        angle = (0.1963f * r * r - 0.9817f) * r + 0.785398163f;
    } else {
        r = (x + abs_y) / (abs_y - x);
        angle = (0.1963f * r * r - 0.9817f) * r + 2.35619449f;
    }
    return (y < 0.0f) ? -angle : angle;
}

struct Shelf1 {
    float b0 = 1.0f, b1 = 0.0f, a1 = 0.0f;
    float x1 = 0.0f, y1 = 0.0f;

    void setup(float fs, float fz_hz, float fp_hz) {
        float kz = tanf(PI_F * fz_hz / fs);
        float kp = tanf(PI_F * fp_hz / fs);
        float num0 = (kz + 1.0f) * kp;
        float num1 = (kz - 1.0f) * kp;
        float den0 = (kp + 1.0f) * kz;
        float den1 = (kp - 1.0f) * kz;
        b0 = num0 / den0;
        b1 = num1 / den0;
        a1 = den1 / den0;
        reset();
    }

    void reset(float init = 0.0f) {
        x1 = init;
        y1 = init;
    }

    inline float process(float x) {
        float y = b0 * x + b1 * x1 - a1 * y1;
        x1 = x;
        y1 = y;
        return y;
    }
};

struct BiquadLP {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
    float a1 = 0.0f, a2 = 0.0f;
    float x1 = 0.0f, x2 = 0.0f, y1 = 0.0f, y2 = 0.0f;
    float ix1 = 0.0f, ix2 = 0.0f, iy1 = 0.0f, iy2 = 0.0f;

    void setup(float fs, float fc_hz, float Q) {
        float fc = std::min(fc_hz, 0.46f * fs);
        float w0 = TWO_PI_F * fc / fs;
        float cw = cosf(w0);
        float sw = sinf(w0);
        float alpha = sw / (2.0f * Q);
        float a0_inv = 1.0f / (1.0f + alpha);
        b0 = ((1.0f - cw) * 0.5f) * a0_inv;
        b1 = (1.0f - cw) * a0_inv;
        b2 = b0;
        a1 = (-2.0f * cw) * a0_inv;
        a2 = (1.0f - alpha) * a0_inv;
        reset();
    }

    void reset() {
        x1 = x2 = y1 = y2 = 0.0f;
        ix1 = ix2 = iy1 = iy2 = 0.0f;
    }

    inline float process_real(float x) {
        float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1; x1 = x;
        y2 = y1; y1 = y;
        return y;
    }

    inline ComplexF process_complex(ComplexF z) {
        float yr = b0 * z.re + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1; x1 = z.re;
        y2 = y1; y1 = yr;
        float yi = b0 * z.im + b1 * ix1 + b2 * ix2 - a1 * iy1 - a2 * iy2;
        ix2 = ix1; ix1 = z.im;
        iy2 = iy1; iy1 = yi;
        return {yr, yi};
    }
};

// zero delay chroma lpf
struct SymmetricFIR11 {
    float h[6] = {};

    void setup(float fs, float fc_hz) {
        float fc_norm = std::clamp(fc_hz / fs, 0.01f, 0.45f);
        float sum = 0.0f;
        for (int k = 0; k <= 5; ++k) {
            float val;
            if (k == 0) {
                val = 2.0f * fc_norm;
            } else {
                float x = TWO_PI_F * fc_norm * static_cast<float>(k);
                val = sinf(x) / (PI_F * static_cast<float>(k));
            }
            float n_idx = static_cast<float>(k + 5);
            float w = 0.42f - 0.5f * cosf(TWO_PI_F * n_idx / 10.0f) + 0.08f * cosf(2.0f * TWO_PI_F * n_idx / 10.0f);
            h[k] = val * w;
            sum += (k == 0) ? h[k] : 2.0f * h[k];
        }
        float inv = 1.0f / sum;
        for (int k = 0; k <= 5; ++k) h[k] *= inv;
    }

    void filter_line(const float* in, float* out, int len) const {
        for (int i = 0; i < len; ++i) {
            float acc = h[0] * in[i];
            for (int k = 1; k <= 5; ++k) {
                int il = (i - k >= 0) ? (i - k) : 0;
                int ir = (i + k < len) ? (i + k) : (len - 1);
                acc += h[k] * (in[il] + in[ir]);
            }
            out[i] = acc;
        }
    }
};

const uint8_t* glyph_5x7(char c) {
    static const uint8_t space[7] = {0,0,0,0,0,0,0};
    static const uint8_t digits[10][7] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E},
        {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
        {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F},
        {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E},
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02},
        {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E},
        {0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E},
        {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},
    };
    if (c >= '0' && c <= '9') return digits[c - '0'];
    struct Entry { char ch; uint8_t rows[7]; };
    static const Entry table[] = {
        {'A', {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}},
        {'B', {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
        {'C', {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}},
        {'D', {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
        {'E', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}},
        {'F', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
        {'G', {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}},
        {'H', {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
        {'I', {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}},
        {'L', {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
        {'M', {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}},
        {'N', {0x11,0x11,0x19,0x15,0x13,0x11,0x11}},
        {'O', {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}},
        {'P', {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}},
        {'R', {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
        {'S', {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}},
        {'T', {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
        {'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}},
        {'V', {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
        {'W', {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}},
        {'X', {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}},
        {'Y', {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}},
        {'Z', {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
        {'d', {0x01,0x01,0x0D,0x13,0x11,0x11,0x0F}},
        {'m', {0x00,0x00,0x1A,0x15,0x15,0x11,0x11}},
        {'z', {0x00,0x00,0x1F,0x02,0x04,0x08,0x1F}},
        {'.', {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}},
        {':', {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}},
        {'-', {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}},
        {'+', {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}},
        {'%', {0x18,0x19,0x02,0x04,0x08,0x13,0x03}},
        {'/', {0x01,0x02,0x02,0x04,0x08,0x08,0x10}},
    };
    for (const auto& e : table) {
        if (e.ch == c) return e.rows;
    }
    return space;
}

void draw_osd_text(std::vector<float>& y_plane, int w, int h, int x0, int y0, const char* text, int scale = 2) {
    int cx = x0;
    for (const char* p = text; *p; ++p) {
        const uint8_t* g = glyph_5x7(*p);
        for (int row = 0; row < 7; ++row) {
            for (int col = 0; col < 5; ++col) {
                if ((g[row] & (1 << (4 - col))) == 0) continue;
                for (int sy = -1; sy <= scale; ++sy) {
                    for (int sx = -1; sx <= scale; ++sx) {
                        int px = cx + col * scale + sx;
                        int py = y0 + row * scale + sy;
                        if (px >= 0 && px < w && py >= 0 && py < h) {
                            bool inner = (sx >= 0 && sx < scale && sy >= 0 && sy < scale);
                            if (inner) y_plane[py * w + px] = 0.96f;
                            else if (y_plane[py * w + px] > 0.15f) y_plane[py * w + px] *= 0.2f;
                        }
                    }
                }
            }
        }
        cx += 6 * scale;
    }
}

void fft256(ComplexF* x) {
    const int N = 256;
    for (int i = 1, j = 0; i < N; ++i) {
        int bit = N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(x[i], x[j]);
    }
    for (int len = 2; len <= N; len <<= 1) {
        float ang = -TWO_PI_F / static_cast<float>(len);
        float wlen_re = cosf(ang);
        float wlen_im = sinf(ang);
        for (int i = 0; i < N; i += len) {
            float w_re = 1.0f, w_im = 0.0f;
            int half = len >> 1;
            for (int j = 0; j < half; ++j) {
                ComplexF u = x[i + j];
                ComplexF v = {
                    x[i + j + half].re * w_re - x[i + j + half].im * w_im,
                    x[i + j + half].re * w_im + x[i + j + half].im * w_re
                };
                x[i + j] = {u.re + v.re, u.im + v.im};
                x[i + j + half] = {u.re - v.re, u.im - v.im};
                float nw_re = w_re * wlen_re - w_im * wlen_im;
                w_im = w_re * wlen_im + w_im * wlen_re;
                w_re = nw_re;
            }
        }
    }
}

inline float clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

inline uint8_t float_to_u8(float v) {
    float c = clamp01(v) * 255.0f + 0.5f;
    return static_cast<uint8_t>(c < 0.0f ? 0.0f : (c > 255.0f ? 255.0f : c));
}

} // namespace

struct VtxSimHandle {
    std::vector<float> y_in;
    std::vector<float> u_in;
    std::vector<float> v_in;
    std::vector<float> cvbs_tx;
    std::vector<float> cvbs_pre;
    std::vector<ComplexF> iq_buf;
    std::vector<float> cvbs_rx;
    std::vector<float> u_line_buf;
    std::vector<float> v_line_buf;
    std::vector<float> u_prev_line;
    std::vector<float> v_prev_line;
    std::vector<float> y_line_buf;
    std::vector<float> u_scratch;
    std::vector<float> v_scratch;
    std::vector<float> u_lp_scratch;
    std::vector<float> v_lp_scratch;
    std::vector<float> cos_sc_lut;
    std::vector<float> sin_sc_lut;
    int   cached_sc_samples = 0;
    float cached_sc_fs = 0.0f;
    float cached_sc_fsc = 0.0f;

    float last_frame_phase = 0.0f;
    float est_line_period = 0.0f;
    float prev_vroll_offset = 0.0f;
};

extern "C" {

VTX_API void vtx_default_params(VtxSimParams* p) {
    if (!p) return;
    std::memset(p, 0, sizeof(*p));
    p->standard = VTX_STD_PAL;
    p->quality_mode = VTX_QUAL_FAST_FIELD;
    p->sample_rate_hz = 0.0f;

    p->frequency_mhz = 5800.0f;
    p->power_mw = 25.0f;
    p->fm_deviation_mhz = 3.2f;
    p->preemphasis_enabled = 1;
    p->pa_nonlinearity = 0.05f;

    p->distance_m = 120.0f;
    p->tx_antenna_dbi = 2.15f;
    p->rx_antenna_dbi = 5.0f;
    p->obstacle_loss_db = 0.0f;
    p->weather_severity = 0.0f;
    p->jammer_level = 0.0f;
    p->manual_snr_override = 0;
    p->manual_snr_db = 24.0f;
    p->multipath_amount = 0.0f;
    p->multipath_delay_ns = 260.0f;
    p->interference_level = 0.0f;
    p->interference_off_mhz = 2.8f;
    p->freq_offset_mhz = 0.0f;
    p->fading_depth = 0.1f;

    p->rx_bandwidth_mhz = 16.0f;
    p->deemphasis_enabled = 1;
    p->sync_lock_strength = 0.75f;
    p->color_killer = 1;
    p->show_vtx_osd = 1;
    p->frame_index = 0;
}

VTX_API VtxSimHandle* vtx_create(int32_t) {
    auto* h = new VtxSimHandle();
    h->y_in.resize(720 * 576);
    h->u_in.resize(720 * 576);
    h->v_in.resize(720 * 576);
    h->cvbs_tx.reserve(900000);
    h->cvbs_pre.reserve(900000);
    h->iq_buf.reserve(900000);
    h->cvbs_rx.reserve(900000);
    h->u_line_buf.resize(2048);
    h->v_line_buf.resize(2048);
    h->u_prev_line.resize(2048);
    h->v_prev_line.resize(2048);
    h->y_line_buf.resize(2048);
    h->u_scratch.resize(2048);
    h->v_scratch.resize(2048);
    h->u_lp_scratch.resize(2048);
    h->v_lp_scratch.resize(2048);
    return h;
}

VTX_API void vtx_destroy(VtxSimHandle* handle) {
    delete handle;
}

VTX_API void vtx_generate_test_card(uint8_t* dst_rgb24, int32_t w, int32_t h, uint32_t frame_index) {
    if (!dst_rgb24 || w <= 0 || h <= 0) return;

    static const uint8_t bars[8][3] = {
        {235, 235, 235}, {191, 191, 0}, {0, 191, 191}, {0, 191, 0},
        {191, 0, 191}, {191, 0, 0}, {0, 0, 191}, {16, 16, 16},
    };

    float t = static_cast<float>(frame_index) * 0.04f;
    int cx = w / 2 + static_cast<int>(sinf(t * 1.1f) * w * 0.08f);
    int cy = h / 2 + static_cast<int>(cosf(t * 0.8f) * h * 0.05f);
    int radius = h / 4;

    for (int y = 0; y < h; ++y) {
        bool grid_y = (y % 48 == 0);
        for (int x = 0; x < w; ++x) {
            uint8_t r = 36, g = 36, b = 36;
            bool grid_x = (x % 48 == 0);

            if (y < h * 2 / 3) {
                if (y > h / 12 && y < h * 7 / 12) {
                    int bi = (x * 8) / w;
                    r = bars[bi][0]; g = bars[bi][1]; b = bars[bi][2];
                } else {
                    if (grid_x || grid_y) { r = g = b = 170; }
                }
            } else if (y < h * 5 / 6) {
                float xf = static_cast<float>(x) / static_cast<float>(w);
                float freq = 10.0f + xf * 140.0f;
                float s = 0.5f + 0.45f * sinf(TWO_PI_F * freq * xf + t * 2.0f);
                uint8_t v = static_cast<uint8_t>(s * 255.0f);
                r = g = b = v;
            } else {
                uint8_t v = static_cast<uint8_t>((x * 255) / std::max(1, w - 1));
                r = g = b = v;
            }

            int dx = x - cx;
            int dy = y - cy;
            int d2 = dx * dx + dy * dy;
            if (std::abs(d2 - radius * radius) < radius * 4) {
                r = 250; g = 250; b = 250;
            }
            if (std::abs(dy - static_cast<int>(dx * 0.25f * sinf(t))) <= 1 && std::abs(dx) < radius) {
                r = 40; g = 240; b = 90;
            }

            size_t idx = static_cast<size_t>((y * w + x) * 3);
            dst_rgb24[idx + 0] = r;
            dst_rgb24[idx + 1] = g;
            dst_rgb24[idx + 2] = b;
        }
    }
}

VTX_API int32_t vtx_process_rgb24(
    VtxSimHandle*       h,
    const uint8_t*      src_rgb24,
    int32_t             src_w,
    int32_t             src_h,
    const VtxSimParams* params_in,
    uint8_t*            dst_rgb24,
    VtxTelemetry*       telemetry,
    float*              out_iq_cf32,
    int32_t             iq_capacity_samples
) {
    if (!h || !src_rgb24 || !dst_rgb24 || src_w <= 0 || src_h <= 0) return -1;

    auto t_start = std::chrono::steady_clock::now();

    VtxSimParams p;
    if (params_in) p = *params_in;
    else vtx_default_params(&p);

    bool is_pal = (p.standard == VTX_STD_PAL);
    bool is_full = (p.quality_mode == VTX_QUAL_FULL_FRAME);

    int out_w = 720;
    int out_h = is_pal ? 576 : 480;

    float fs = (p.sample_rate_hz > 1e6f)
        ? std::clamp(p.sample_rate_hz, 12.0e6f, 25.0e6f)
        : (is_full ? 18.0e6f : 16.0e6f);

    float line_us   = is_pal ? 64.0f : 63.5555f;
    float hsync_us  = 4.7f;
    float bporch_us = is_pal ? 5.7f : 4.7f;
    float burst_start_us = is_pal ? 5.6f : 5.3f;
    float burst_len_us   = is_pal ? 2.25f : 2.5f;
    float active_start_us = hsync_us + bporch_us;
    float active_len_us   = is_pal ? 52.0f : 52.6f;

    float f_sc = is_pal ? 4433618.75f : 3579545.45f;
    float sync_v  = is_pal ? -0.30f : -0.286f;
    float blank_v = 0.0f;
    float black_v = is_pal ? 0.0f : 0.054f;
    float active_scale = is_pal ? 0.70f : 0.646f;
    float burst_amp = is_pal ? 0.15f : 0.143f;

    int n_line = static_cast<int>(roundf(line_us * 1e-6f * fs));
    int n_hsync = static_cast<int>(roundf(hsync_us * 1e-6f * fs));
    int n_burst_s = static_cast<int>(roundf(burst_start_us * 1e-6f * fs));
    int n_burst_e = static_cast<int>(roundf((burst_start_us + burst_len_us) * 1e-6f * fs));
    int n_act_s = static_cast<int>(roundf(active_start_us * 1e-6f * fs));
    int n_act_len = static_cast<int>(roundf(active_len_us * 1e-6f * fs));

    int vbi_sync_lines = 4;
    int vbi_blank_lines = 6;
    int vbi_total = vbi_sync_lines + vbi_blank_lines;
    int num_fields = is_full ? 2 : 1;
    int field_active_lines = out_h / 2;
    int lines_per_field = vbi_total + field_active_lines;
    int total_lines = num_fields * lines_per_field;
    int total_samples = total_lines * n_line;

    // scale & rgb->yuv
    for (int y = 0; y < out_h; ++y) {
        float fy = (static_cast<float>(y) + 0.5f) * static_cast<float>(src_h) / static_cast<float>(out_h) - 0.5f;
        int y0 = std::clamp(static_cast<int>(floorf(fy)), 0, src_h - 1);
        int y1 = std::min(y0 + 1, src_h - 1);
        float wy1 = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);
        float wy0 = 1.0f - wy1;

        for (int x = 0; x < out_w; ++x) {
            float fx = (static_cast<float>(x) + 0.5f) * static_cast<float>(src_w) / static_cast<float>(out_w) - 0.5f;
            int x0 = std::clamp(static_cast<int>(floorf(fx)), 0, src_w - 1);
            int x1 = std::min(x0 + 1, src_w - 1);
            float wx1 = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);
            float wx0 = 1.0f - wx1;

            const uint8_t* p00 = src_rgb24 + (y0 * src_w + x0) * 3;
            const uint8_t* p01 = src_rgb24 + (y0 * src_w + x1) * 3;
            const uint8_t* p10 = src_rgb24 + (y1 * src_w + x0) * 3;
            const uint8_t* p11 = src_rgb24 + (y1 * src_w + x1) * 3;

            float w00 = wy0 * wx0, w01 = wy0 * wx1, w10 = wy1 * wx0, w11 = wy1 * wx1;
            float r = (p00[0]*w00 + p01[0]*w01 + p10[0]*w10 + p11[0]*w11) * (1.0f / 255.0f);
            float g = (p00[1]*w00 + p01[1]*w01 + p10[1]*w10 + p11[1]*w11) * (1.0f / 255.0f);
            float b = (p00[2]*w00 + p01[2]*w01 + p10[2]*w10 + p11[2]*w11) * (1.0f / 255.0f);

            float Y = 0.299f * r + 0.587f * g + 0.114f * b;
            float U = 0.492111f * (b - Y);
            float V = 0.877283f * (r - Y);

            int idx = y * out_w + x;
            h->y_in[idx] = Y;
            h->u_in[idx] = U;
            h->v_in[idx] = V;
        }
    }

    // fspl 5.8ghz link budget
    float freq_mhz = std::clamp(p.frequency_mhz, 5100.0f, 6100.0f);
    float dist_m = std::max(1.0f, p.distance_m);
    float power_mw = std::clamp(p.power_mw, 1.0f, 5000.0f);
    float tx_dbm = 10.0f * log10f(power_mw);
    float fspl_db = 20.0f * log10f(dist_m) + 20.0f * log10f(freq_mhz) - 27.55f;
    float rx_bw_hz = std::clamp(p.rx_bandwidth_mhz, 6.0f, 24.0f) * 1e6f;
    float noise_floor_dbm = -174.0f + 10.0f * log10f(rx_bw_hz) + 5.5f;

    float fade_db = 0.0f;
    if (p.fading_depth > 0.001f) {
        float ft = static_cast<float>(p.frame_index) * 0.11f;
        float wave = 0.55f * sinf(ft * 1.3f) + 0.30f * sinf(ft * 3.1f + 1.1f) + 0.15f * cosf(ft * 5.7f);
        fade_db = p.fading_depth * 7.0f * (0.5f - 0.5f * wave);
    }
    float w_sev = std::clamp(p.weather_severity, 0.0f, 1.0f);
    float weather_loss_db = w_sev * 11.5f + w_sev * 3.5f * (0.5f + 0.5f * sinf(static_cast<float>(p.frame_index) * 0.37f));

    float rx_power_dbm = tx_dbm + p.tx_antenna_dbi + p.rx_antenna_dbi - fspl_db - p.obstacle_loss_db - weather_loss_db - fade_db;
    float snr_db = p.manual_snr_override ? p.manual_snr_db : (rx_power_dbm - noise_floor_dbm);
    snr_db = std::clamp(snr_db, -6.0f, 55.0f);

    if (p.show_vtx_osd) {
        char buf[64];
        snprintf(buf, sizeof(buf), "VTX %dMW  %dMHZ", static_cast<int>(power_mw + 0.5f), static_cast<int>(freq_mhz + 0.5f));
        draw_osd_text(h->y_in, out_w, out_h, 24, 22, buf, 2);

        snprintf(buf, sizeof(buf), "SNR:%+4.1FdB  %4dM", snr_db, static_cast<int>(dist_m + 0.5f));
        draw_osd_text(h->y_in, out_w, out_h, 24, out_h - 40, buf, 2);

        snprintf(buf, sizeof(buf), "RX:%+5.1FdBm", rx_power_dbm);
        draw_osd_text(h->y_in, out_w, out_h, out_w - 210, out_h - 40, buf, 2);

        int cx = out_w / 2, cy = out_h / 2;
        for (int dx = -10; dx <= 10; ++dx) {
            if (std::abs(dx) >= 3) {
                h->y_in[cy * out_w + cx + dx] = 0.92f;
                h->y_in[(cy + 1) * out_w + cx + dx] = 0.12f;
            }
        }
        for (int dy = -8; dy <= 8; ++dy) {
            if (std::abs(dy) >= 3) {
                h->y_in[(cy + dy) * out_w + cx] = 0.92f;
                h->y_in[(cy + dy) * out_w + cx + 1] = 0.12f;
            }
        }
    }

    // cvbs encode
    h->cvbs_tx.resize(total_samples);
    if (h->cached_sc_samples != total_samples || h->cached_sc_fs != fs || h->cached_sc_fsc != f_sc) {
        h->cos_sc_lut.resize(total_samples);
        h->sin_sc_lut.resize(total_samples);
        float w_sc = TWO_PI_F * f_sc / fs;
        for (int n = 0; n < total_samples; ++n) {
            float ph = w_sc * static_cast<float>(n);
            h->cos_sc_lut[n] = cosf(ph);
            h->sin_sc_lut[n] = sinf(ph);
        }
        h->cached_sc_samples = total_samples;
        h->cached_sc_fs = fs;
        h->cached_sc_fsc = f_sc;
    }

    SymmetricFIR11 chroma_fir;
    chroma_fir.setup(fs, 1.35e6f);
    if (static_cast<int>(h->u_scratch.size()) < n_act_len) {
        h->u_scratch.resize(n_act_len);
        h->v_scratch.resize(n_act_len);
        h->u_lp_scratch.resize(n_act_len);
        h->v_lp_scratch.resize(n_act_len);
    }

    float act_scale_x = static_cast<float>(out_w) / static_cast<float>(n_act_len);

    for (int f = 0; f < num_fields; ++f) {
        for (int l = 0; l < lines_per_field; ++l) {
            int g_line = f * lines_per_field + l;
            int base = g_line * n_line;
            float* line_out = h->cvbs_tx.data() + base;

            if (l < vbi_sync_lines) {
                int half = n_line / 2;
                int serration = n_hsync;
                for (int i = 0; i < n_line; ++i) {
                    int ih = i % half;
                    line_out[i] = (ih < (half - serration)) ? sync_v : blank_v;
                }
                continue;
            }

            if (l < vbi_total) {
                float v_sign = is_pal ? (((g_line & 1) == 0) ? 1.0f : -1.0f) : 1.0f;
                for (int i = 0; i < n_line; ++i) {
                    float v = blank_v;
                    if (i < n_hsync) {
                        v = sync_v;
                    } else if (i >= n_burst_s && i < n_burst_e) {
                        float c = h->cos_sc_lut[base + i];
                        float s = h->sin_sc_lut[base + i];
                        v = is_pal ? (burst_amp * 0.70710678f * (-c + v_sign * s)) : (burst_amp * (-c));
                    }
                    line_out[i] = v;
                }
                continue;
            }

            int active_idx = l - vbi_total;
            int src_row = is_full
                ? std::min(out_h - 1, active_idx * 2 + f)
                : std::min(out_h - 1, active_idx * 2);

            const float* y_row = h->y_in.data() + src_row * out_w;
            const float* u_row = h->u_in.data() + src_row * out_w;
            const float* v_row = h->v_in.data() + src_row * out_w;
            float v_sign = is_pal ? (((g_line & 1) == 0) ? 1.0f : -1.0f) : 1.0f;

            for (int k = 0; k < n_act_len; ++k) {
                float px = (static_cast<float>(k) + 0.5f) * act_scale_x - 0.5f;
                int x0 = std::clamp(static_cast<int>(floorf(px)), 0, out_w - 1);
                int x1 = std::min(x0 + 1, out_w - 1);
                float wx = std::clamp(px - static_cast<float>(x0), 0.0f, 1.0f);
                h->u_scratch[k] = u_row[x0] * (1.0f - wx) + u_row[x1] * wx;
                h->v_scratch[k] = v_row[x0] * (1.0f - wx) + v_row[x1] * wx;
            }
            chroma_fir.filter_line(h->u_scratch.data(), h->u_lp_scratch.data(), n_act_len);
            chroma_fir.filter_line(h->v_scratch.data(), h->v_lp_scratch.data(), n_act_len);

            for (int i = 0; i < n_line; ++i) {
                float val = blank_v;
                if (i < n_hsync) {
                    val = sync_v;
                    if (i < 2) val *= 0.5f * (i + 1);
                    else if (i >= n_hsync - 2) val *= 0.5f * (n_hsync - i);
                } else if (i >= n_burst_s && i < n_burst_e) {
                    float c = h->cos_sc_lut[base + i];
                    float s = h->sin_sc_lut[base + i];
                    float env = 1.0f;
                    if (i - n_burst_s < 4) env = 0.25f * static_cast<float>(i - n_burst_s + 1);
                    else if (n_burst_e - 1 - i < 4) env = 0.25f * static_cast<float>(n_burst_e - i);
                    val = is_pal ? (env * burst_amp * 0.70710678f * (-c + v_sign * s)) : (env * burst_amp * (-c));
                } else if (i >= n_act_s && i < n_act_s + n_act_len) {
                    int k = i - n_act_s;
                    float px = (static_cast<float>(k) + 0.5f) * act_scale_x - 0.5f;
                    int x0 = std::clamp(static_cast<int>(floorf(px)), 0, out_w - 1);
                    int x1 = std::min(x0 + 1, out_w - 1);
                    float wx = std::clamp(px - static_cast<float>(x0), 0.0f, 1.0f);
                    float Y = y_row[x0] * (1.0f - wx) + y_row[x1] * wx;
                    float U = h->u_lp_scratch[k];
                    float V = h->v_lp_scratch[k];

                    float c = h->cos_sc_lut[base + i];
                    float s = h->sin_sc_lut[base + i];
                    val = black_v + active_scale * (Y + U * c + v_sign * V * s);
                }
                line_out[i] = val;
            }
        }
    }

    // fm vtx mod
    h->cvbs_pre.resize(total_samples);
    h->iq_buf.resize(total_samples);

    BiquadLP tx_vid_lp;
    tx_vid_lp.setup(fs, is_pal ? 5.8e6f : 4.8e6f, 0.7071f);
    Shelf1 pre_emp;
    pre_emp.setup(fs, 1.0e6f, 2.4e6f);

    float fm_dev_hz = std::clamp(p.fm_deviation_mhz, 1.5f, 6.0f) * 1.0e6f;
    float freq_off_hz = std::clamp(p.freq_offset_mhz, -4.0f, 4.0f) * 1.0e6f;
    float fm_gain = TWO_PI_F * fm_dev_hz / (0.5f * fs);
    float off_step = TWO_PI_F * freq_off_hz / fs;
    float pa_sat = std::clamp(p.pa_nonlinearity, 0.0f, 1.0f);

    float phase = h->last_frame_phase;
    for (int n = 0; n < total_samples; ++n) {
        float v = tx_vid_lp.process_real(h->cvbs_tx[n]);
        if (p.preemphasis_enabled) v = pre_emp.process(v);
        h->cvbs_pre[n] = v;

        float v_mod = v - 0.20f;
        phase += off_step + fm_gain * v_mod;
        if (phase > PI_F) phase -= TWO_PI_F;
        else if (phase < -PI_F) phase += TWO_PI_F;

        float re, im;
        g_sincos_lut.sincos(phase, re, im);
        if (pa_sat > 0.001f) {
            float g = 1.0f + 0.6f * pa_sat;
            re = tanhf(re * g) / tanhf(g);
            im = tanhf(im * g) / tanhf(g);
        }
        h->iq_buf[n] = {re, im};
    }
    h->last_frame_phase = phase;

    // multipath ghosts
    if (p.multipath_amount > 0.002f) {
        float mp = std::clamp(p.multipath_amount, 0.0f, 1.0f);
        int d1 = std::max(1, static_cast<int>(p.multipath_delay_ns * 1e-9f * fs));
        int d2 = std::max(2, static_cast<int>(d1 * 2.15f));
        float g1 = 0.55f * mp;
        float g2 = 0.28f * mp;
        float th1 = 1.7f + 0.23f * static_cast<float>(p.frame_index);
        float th2 = 4.1f - 0.17f * static_cast<float>(p.frame_index);
        ComplexF c1 = {g1 * cosf(th1), g1 * sinf(th1)};
        ComplexF c2 = {g2 * cosf(th2), g2 * sinf(th2)};
        float norm = 1.0f / (1.0f + g1 * 0.4f);

        for (int n = total_samples - 1; n >= 0; --n) {
            ComplexF z = h->iq_buf[n];
            if (n >= d1) {
                ComplexF z1 = h->iq_buf[n - d1];
                z.re += z1.re * c1.re - z1.im * c1.im;
                z.im += z1.re * c1.im + z1.im * c1.re;
            }
            if (n >= d2) {
                ComplexF z2 = h->iq_buf[n - d2];
                z.re += z2.re * c2.re - z2.im * c2.im;
                z.im += z2.re * c2.im + z2.im * c2.re;
            }
            h->iq_buf[n] = {z.re * norm, z.im * norm};
        }
    }

    // 2nd vtx interference
    if (p.interference_level > 0.002f) {
        float int_amp = std::clamp(p.interference_level, 0.0f, 1.5f) * 0.95f;
        float int_off = p.interference_off_mhz * 1.0e6f;
        float int_step = TWO_PI_F * int_off / fs;
        float iph = static_cast<float>(p.frame_index) * 1.93f;
        float line_w = TWO_PI_F / static_cast<float>(n_line);
        for (int n = 0; n < total_samples; ++n) {
            float mod = 0.6f * sinf(line_w * static_cast<float>(n)) + 0.3f * sinf(3.7f * line_w * static_cast<float>(n));
            iph += int_step + fm_gain * 0.35f * mod;
            if (iph > PI_F) iph -= TWO_PI_F;
            else if (iph < -PI_F) iph += TWO_PI_F;
            float ire, iim;
            g_sincos_lut.sincos(iph, ire, iim);
            h->iq_buf[n].re += int_amp * ire;
            h->iq_buf[n].im += int_amp * iim;
        }
    }

    float snr_lin = powf(10.0f, snr_db / 10.0f);
    float bw_ratio = fs / std::min(fs, rx_bw_hz);
    float noise_var_total = bw_ratio / std::max(0.05f, snr_lin);
    float sigma = sqrtf(0.5f * noise_var_total);

    FastRng rng(0x9E3779B9u ^ (p.frame_index * 2654435761u + 17u));
    for (int n = 0; n < total_samples; ++n) {
        h->iq_buf[n].re += sigma * rng.next_normal_fast();
        h->iq_buf[n].im += sigma * rng.next_normal_fast();
    }

    // ew sweep jammer
    if (p.jammer_level > 0.002f) {
        float j_lvl = std::clamp(p.jammer_level, 0.0f, 1.5f);
        float j_amp = j_lvl * 1.15f;
        float j_noise_sigma = j_lvl * 0.45f;
        float j_ph = static_cast<float>(p.frame_index) * 2.41f;
        float sweep_rate = TWO_PI_F * 7.5f / static_cast<float>(std::max(1, total_samples));
        float max_sweep_step = TWO_PI_F * (6.5e6f / fs);
        for (int n = 0; n < total_samples; ++n) {
            float sweep = sinf(sweep_rate * static_cast<float>(n) + static_cast<float>(p.frame_index) * 0.7f);
            j_ph += max_sweep_step * sweep + 0.35f * rng.next_normal_fast();
            if (j_ph > PI_F) j_ph -= TWO_PI_F;
            else if (j_ph < -PI_F) j_ph += TWO_PI_F;
            float jre, jim;
            g_sincos_lut.sincos(j_ph, jre, jim);
            h->iq_buf[n].re += j_amp * jre + j_noise_sigma * rng.next_normal_fast();
            h->iq_buf[n].im += j_amp * jim + j_noise_sigma * rng.next_normal_fast();
        }
    }

    int iq_written = (out_iq_cf32 && iq_capacity_samples > 0)
        ? std::min(total_samples, iq_capacity_samples) : 0;
    if (iq_written > 0) {
        std::memcpy(out_iq_cf32, h->iq_buf.data(), static_cast<size_t>(iq_written) * 2 * sizeof(float));
    }

    if (telemetry) {
        ComplexF fft_in[256];
        int spec_start = std::max(0, total_samples / 2 - 128);
        for (int k = 0; k < 256; ++k) {
            float w = 0.5f * (1.0f - cosf(TWO_PI_F * static_cast<float>(k) / 255.0f));
            ComplexF z = (spec_start + k < total_samples) ? h->iq_buf[spec_start + k] : ComplexF{0, 0};
            fft_in[k] = {z.re * w, z.im * w};
        }
        fft256(fft_in);
        for (int k = 0; k < 256; ++k) {
            int sk = (k + 128) & 255;
            float pwr = fft_in[sk].re * fft_in[sk].re + fft_in[sk].im * fft_in[sk].im + 1e-12f;
            telemetry->rf_spectrum_db[k] = 10.0f * log10f(pwr / (256.0f * 256.0f));
        }
    }

    // vrx if filter + fm demod
    BiquadLP if_bq1, if_bq2;
    float if_fc = std::clamp(rx_bw_hz * 0.5f, 2.5e6f, 0.46f * fs);
    if_bq1.setup(fs, if_fc, 0.5411961f);
    if_bq2.setup(fs, if_fc, 1.3065630f);

    BiquadLP rx_vid_lp;
    rx_vid_lp.setup(fs, is_pal ? 5.8e6f : 4.8e6f, 0.7071f);
    Shelf1 de_emp;
    de_emp.setup(fs, 2.4e6f, 1.0e6f);

    h->cvbs_rx.resize(total_samples);
    float inv_fm_gain = 1.0f / fm_gain;
    ComplexF z_prev = {1.0f, 0.0f};

    for (int n = 0; n < total_samples; ++n) {
        ComplexF z = if_bq2.process_complex(if_bq1.process_complex(h->iq_buf[n]));
        float prod_re = z.re * z_prev.re + z.im * z_prev.im;
        float prod_im = z.im * z_prev.re - z.re * z_prev.im;
        z_prev = z;

        float dphi = fast_atan2f(prod_im, prod_re);
        float v = dphi * inv_fm_gain + 0.20f;
        if (p.deemphasis_enabled) v = de_emp.process(v);
        v = rx_vid_lp.process_real(v);
        h->cvbs_rx[n] = v;
    }

    // sync tip dc clamp
    float sync_est = sync_v;
    {
        int step = std::max(1, total_samples / 2000);
        std::vector<float> mins;
        mins.reserve(2050);
        for (int n = 0; n < total_samples; n += step) mins.push_back(h->cvbs_rx[n]);
        std::sort(mins.begin(), mins.end());
        size_t pct_idx = std::min(mins.size() - 1, mins.size() * 4 / 100);
        sync_est = mins[pct_idx];
    }
    float dc_shift = sync_v - sync_est;
    float clamp_gain = (fabsf(p.freq_offset_mhz) > 2.2f) ? 0.5f : 1.0f;
    for (int n = 0; n < total_samples; ++n) h->cvbs_rx[n] += dc_shift * clamp_gain;

    if (telemetry) {
        int mid_line = std::min(total_lines - 1, vbi_total + field_active_lines / 2);
        int base = mid_line * n_line;
        for (int k = 0; k < 256; ++k) {
            int idx = base + (k * n_line) / 256;
            telemetry->cvbs_line_v[k] = (idx < total_samples) ? h->cvbs_rx[idx] : 0.0f;
        }
    }

    float sync_thresh = sync_v * 0.5f;
    float pll_alpha = std::clamp(p.sync_lock_strength, 0.08f, 1.0f);

    // chek vsync
    bool vsync_ok = false;
    {
        int win = std::max(8, n_hsync * 4);
        int run_sync = 0;
        for (int n = 0; n < std::min(total_samples, n_line * (vbi_sync_lines + 4)); ++n) {
            if (h->cvbs_rx[n] < sync_thresh) run_sync++;
            else run_sync = std::max(0, run_sync - 2);
            if (run_sync > win) {
                vsync_ok = true;
                break;
            }
        }
        if (!vsync_ok) {
            h->prev_vroll_offset = fmodf(h->prev_vroll_offset + 14.0f, static_cast<float>(field_active_lines));
        } else {
            h->prev_vroll_offset = 0.0f;
        }
    }

    int hsync_locked_lines = 0;
    int color_burst_good_lines = 0;
    float cos_theta_avg = 1.0f;
    float sin_theta_avg = 0.0f;
    float burst_snr_avg = 0.0f;
    int last_v_sign = 1;

    std::fill(h->u_prev_line.begin(), h->u_prev_line.end(), 0.0f);
    std::fill(h->v_prev_line.begin(), h->v_prev_line.end(), 0.0f);
    std::fill(dst_rgb24, dst_rgb24 + out_w * out_h * 3, 0);

    for (int f = 0; f < num_fields; ++f) {
        float line_pos = static_cast<float>(f * lines_per_field * n_line);
        float period = static_cast<float>(n_line);

        for (int l = 0; l < lines_per_field; ++l) {
            int expected = static_cast<int>(roundf(line_pos));
            int search_r = static_cast<int>(n_hsync * 1.8f);
            int detected_edge = -1;
            int min_edge_dist = search_r + 1;

            int s_lo = std::max(2, expected - search_r);
            int s_hi = std::min(total_samples - n_hsync - 1, expected + search_r);
            for (int i = s_lo; i < s_hi; ++i) {
                if (h->cvbs_rx[i - 1] >= sync_thresh && h->cvbs_rx[i] < sync_thresh) {
                    int low_cnt = 0;
                    int check_len = std::min(n_hsync, total_samples - i);
                    for (int k = 0; k < check_len; ++k) {
                        if (h->cvbs_rx[i + k] < sync_thresh) low_cnt++;
                    }
                    if (low_cnt > check_len / 2) {
                        int dist = std::abs(i - expected);
                        if (dist < min_edge_dist) {
                            min_edge_dist = dist;
                            detected_edge = i;
                        }
                    }
                }
            }

            int line_start = expected;
            if (detected_edge >= 0) {
                hsync_locked_lines++;
                float err = static_cast<float>(detected_edge - expected);
                float pull = pll_alpha;
                line_start = static_cast<int>(roundf(line_pos + pull * err));
                period = period + 0.05f * pull * err;
                period = std::clamp(period, static_cast<float>(n_line) * 0.96f, static_cast<float>(n_line) * 1.04f);
                line_pos = static_cast<float>(line_start) + period;
            } else {
                line_start = expected;
                line_pos += period;
            }

            if (l < vbi_total || line_start < 0 || line_start + n_act_s + n_act_len >= total_samples)
                continue;

            float blank_est = 0.0f;
            {
                int b0 = line_start + n_hsync + 2;
                int b1 = std::min(total_samples, line_start + n_burst_s - 1);
                if (b1 > b0) {
                    for (int k = b0; k < b1; ++k) blank_est += h->cvbs_rx[k];
                    blank_est /= static_cast<float>(b1 - b0);
                }
            }

            // pal burst pll
            float ib = 0.0f, qb = 0.0f, wsum = 0.0f, b_pwr = 0.0f;
            int b_len = n_burst_e - n_burst_s;
            for (int k = 0; k < b_len; ++k) {
                int idx = line_start + n_burst_s + k;
                float w = 0.5f * (1.0f - cosf(TWO_PI_F * static_cast<float>(k) / std::max(1, b_len - 1)));
                float s_val = (h->cvbs_rx[idx] - blank_est);
                ib += 2.0f * s_val * w * h->cos_sc_lut[idx];
                qb += 2.0f * s_val * w * h->sin_sc_lut[idx];
                b_pwr += s_val * s_val * w;
                wsum += w;
            }
            if (wsum > 0.0f) {
                ib /= wsum;
                qb /= wsum;
                b_pwr /= wsum;
            }
            float b_mag = sqrtf(ib * ib + qb * qb);
            float b_noise_pwr = std::max(1e-6f, b_pwr - 0.5f * b_mag * b_mag);
            float b_purity = std::clamp((0.5f * b_mag * b_mag) / (0.5f * b_mag * b_mag + b_noise_pwr * 1.4f), 0.0f, 1.0f);

            int v_sign_int = 1;
            if (is_pal) {
                float e_pos_re = -cos_theta_avg + sin_theta_avg;
                float e_pos_im =  sin_theta_avg + cos_theta_avg;
                float e_neg_re = -cos_theta_avg - sin_theta_avg;
                float e_neg_im =  sin_theta_avg - cos_theta_avg;
                float dot_pos = ib * e_pos_re + qb * e_pos_im;
                float dot_neg = ib * e_neg_re + qb * e_neg_im;
                int detected_v = (dot_pos >= dot_neg) ? 1 : -1;
                v_sign_int = (b_mag > burst_amp * 0.35f) ? detected_v : -last_v_sign;
                last_v_sign = v_sign_int;
            }
            float v_sign = static_cast<float>(v_sign_int);

            if (b_mag > burst_amp * 0.25f) {
                float c_th, s_th;
                if (is_pal) {
                    float norm_b = 1.0f / (1.41421356f * b_mag);
                    c_th = (v_sign * qb - ib) * norm_b;
                    s_th = v_sign * (ib + v_sign * qb) * norm_b;
                } else {
                    float norm_b = 1.0f / b_mag;
                    c_th = -ib * norm_b;
                    s_th =  qb * norm_b;
                }
                float b_alpha = 0.28f;
                cos_theta_avg = (1.0f - b_alpha) * cos_theta_avg + b_alpha * c_th;
                sin_theta_avg = (1.0f - b_alpha) * sin_theta_avg + b_alpha * s_th;
                float nrm = sqrtf(cos_theta_avg * cos_theta_avg + sin_theta_avg * sin_theta_avg) + 1e-6f;
                cos_theta_avg /= nrm;
                sin_theta_avg /= nrm;
            }

            float b_ratio = (b_mag / burst_amp) * b_purity;
            burst_snr_avg = 0.9f * burst_snr_avg + 0.1f * b_ratio;
            if (b_ratio > 0.40f) color_burst_good_lines++;

            // color killer thershold
            float chroma_agc = std::clamp(burst_amp / std::max(0.25f * burst_amp, b_mag), 0.7f, 1.45f);
            float chroma_gain = chroma_agc;
            if (p.color_killer) {
                if (burst_snr_avg < 0.25f) chroma_gain = 0.0f;
                else if (burst_snr_avg < 0.50f) chroma_gain *= (burst_snr_avg - 0.25f) / 0.25f;
            }

            float act_inv_scale = 1.0f / active_scale;
            for (int k = 0; k < n_act_len; ++k) {
                int idx = line_start + n_act_s + k;
                float sig = (h->cvbs_rx[idx] - (blank_est + black_v)) * act_inv_scale;
                float c0 = h->cos_sc_lut[idx];
                float s0 = h->sin_sc_lut[idx];
                float c_ref = c0 * cos_theta_avg - s0 * sin_theta_avg;
                float s_ref = s0 * cos_theta_avg + c0 * sin_theta_avg;

                h->u_scratch[k] = 2.0f * sig * c_ref;
                h->v_scratch[k] = 2.0f * v_sign * sig * s_ref;
                h->y_line_buf[k] = sig;
            }
            chroma_fir.filter_line(h->u_scratch.data(), h->u_line_buf.data(), n_act_len);
            chroma_fir.filter_line(h->v_scratch.data(), h->v_line_buf.data(), n_act_len);

            int active_idx = l - vbi_total;
            int rolled_idx = (active_idx + static_cast<int>(h->prev_vroll_offset)) % field_active_lines;
            int dst_row = is_full
                ? std::min(out_h - 1, rolled_idx * 2 + f)
                : std::min(out_h - 1, rolled_idx * 2);

            for (int k = 0; k < n_act_len; ++k) {
                int idx = line_start + n_act_s + k;
                float c0 = h->cos_sc_lut[idx];
                float s0 = h->sin_sc_lut[idx];
                float c_ref = c0 * cos_theta_avg - s0 * sin_theta_avg;
                float s_ref = s0 * cos_theta_avg + c0 * sin_theta_avg;

                float u_cur = h->u_line_buf[k];
                float v_cur = h->v_line_buf[k];
                float chroma_sub = u_cur * c_ref + v_sign * v_cur * s_ref;
                h->y_line_buf[k] -= chroma_sub;

                if (is_pal && active_idx > 0) {
                    float u_comb = 0.5f * (u_cur + h->u_prev_line[k]);
                    float v_comb = 0.5f * (v_cur + h->v_prev_line[k]);
                    h->u_prev_line[k] = u_cur;
                    h->v_prev_line[k] = v_cur;
                    h->u_line_buf[k] = u_comb * chroma_gain;
                    h->v_line_buf[k] = v_comb * chroma_gain;
                } else {
                    h->u_prev_line[k] = u_cur;
                    h->v_prev_line[k] = v_cur;
                    h->u_line_buf[k] = u_cur * chroma_gain;
                    h->v_line_buf[k] = v_cur * chroma_gain;
                }
            }

            float inv_scale = static_cast<float>(n_act_len) / static_cast<float>(out_w);
            uint8_t* row_out = dst_rgb24 + dst_row * out_w * 3;
            for (int x = 0; x < out_w; ++x) {
                float fk = (static_cast<float>(x) + 0.5f) * inv_scale - 0.5f;
                int k0 = std::clamp(static_cast<int>(floorf(fk)), 0, n_act_len - 1);
                int k1 = std::min(k0 + 1, n_act_len - 1);
                float wk = std::clamp(fk - static_cast<float>(k0), 0.0f, 1.0f);

                float Y = h->y_line_buf[k0] * (1.0f - wk) + h->y_line_buf[k1] * wk;
                float U = h->u_line_buf[k0] * (1.0f - wk) + h->u_line_buf[k1] * wk;
                float V = h->v_line_buf[k0] * (1.0f - wk) + h->v_line_buf[k1] * wk;

                float r = Y + 1.13983f * V;
                float g = Y - 0.39465f * U - 0.58060f * V;
                float b = Y + 2.03211f * U;

                row_out[x * 3 + 0] = float_to_u8(r);
                row_out[x * 3 + 1] = float_to_u8(g);
                row_out[x * 3 + 2] = float_to_u8(b);
            }

            if (!is_full && dst_row + 1 < out_h) {
                std::memcpy(dst_rgb24 + (dst_row + 1) * out_w * 3, row_out, out_w * 3);
            }
        }
    }

    if (telemetry) {
        auto t_end = std::chrono::steady_clock::now();
        float ms = std::chrono::duration<float, std::milli>(t_end - t_start).count();
        telemetry->fspl_db = fspl_db;
        telemetry->rx_power_dbm = rx_power_dbm;
        telemetry->noise_floor_dbm = noise_floor_dbm;
        telemetry->snr_db = snr_db;
        telemetry->rssi_pct = std::clamp((snr_db + 2.0f) * (100.0f / 32.0f), 0.0f, 100.0f);
        telemetry->hsync_lock_pct = 100.0f * static_cast<float>(hsync_locked_lines) / static_cast<float>(std::max(1, total_lines));
        int active_total = num_fields * field_active_lines;
        telemetry->burst_lock_pct = 100.0f * static_cast<float>(color_burst_good_lines) / static_cast<float>(std::max(1, active_total));
        telemetry->vsync_locked = vsync_ok ? 1 : 0;
        telemetry->color_active = (telemetry->burst_lock_pct > 25.0f || !p.color_killer) ? 1 : 0;
        telemetry->out_width = out_w;
        telemetry->out_height = out_h;
        telemetry->iq_sample_count = total_samples;
        telemetry->process_time_ms = ms;
    }

    return iq_written;
}

} // extern "C"
