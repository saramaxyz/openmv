/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (C) 2026 Sarama
 *
 * Port of kinematic-pipeline/feature_extraction.py FeatureExtractor (fs 100 Hz, nperseg 50, low-pass 5 Hz, high-pass
 * 0.1 Hz) with no MicroPython dependency, so the same source is unit-tested on the host against scipy
 * (firmware/tests/c/run_kin_features_core_test.py). Double precision on purpose: the reference runs in float64, the
 * 0.1 Hz high-pass has poles within 0.003 of the unit circle, and a 2 s window costs a few milliseconds even with
 * software doubles. Every operation follows the reference's order so the results agree to rounding.
 *
 * Input: n rows of 6 floats [ax ay az (g), gx gy gz (deg/s)] at 100 Hz (the reference window is 200 rows).
 * Output: 12 accel features then 19 gyro features:
 *   accel: mean x y z, std x y z, range |a|, sma, welch dominant Hz, spectral entropy, skew x, kurtosis x
 *   gyro:  mean x y z, std x y z, range x y z, mean jerk, rotation energy, welch dominant Hz, spectral entropy,
 *          zero crossings (the reference takes signbit of a magnitude, so it is always 0), skew x, kurtosis x,
 *          corr xy, yz, xz
 */
#ifndef KIN_FEATURES_CORE_H
#define KIN_FEATURES_CORE_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "kin_filter_constants.h"

/* The firmware builds with -fsingle-precision-constant and -Werror=double-promotion: an unsuffixed literal is a 32-bit float
 * there. Constants that are exact in float are bound to named doubles once; everything else (pi, the filter coefficients) is
 * carried as raw IEEE-754 bits. Host test: firmware/tests/c/run_kin_features_core_test.py (also builds with those flags). */
static const double K_ZERO = 0.0, K_HALF = 0.5, K_ONE = 1.0, K_TWO = 2.0, K_THREE = 3.0, K_ONEHALF = 1.5, K_FS = 100.0;
static const double K_EPS = 2.220446049250313e-16;   /* 2^-52, exact in float */
#define KIN_NAN ((double) NAN)
#define KIN_INF ((double) INFINITY)

#define KIN_ACCEL_FEATURES  (12)
#define KIN_GYRO_FEATURES   (19)
#define KIN_FEATURES        (KIN_ACCEL_FEATURES + KIN_GYRO_FEATURES)
#define KIN_MAX_N           (512)
#define KIN_PAD             (15)          /* scipy filtfilt default padlen = 3 * max(len(a), len(b)) */
#define KIN_NPERSEG         (50)
#define KIN_NOVERLAP        (25)
#define KIN_BINS            ((KIN_NPERSEG / 2) + 1)

typedef struct {
    double lp_b[5], lp_a[5], lp_zi[4], hp_b[5], hp_a[5], hp_zi[4];
    double pi;
    bool ready;
    double axis[6][KIN_MAX_N];                 /* filtered ax ay az gx gy gz */
    double ext[KIN_MAX_N + (2 * KIN_PAD)];     /* odd-extended signal */
    double fwd[KIN_MAX_N + (2 * KIN_PAD)];
    double rev[KIN_MAX_N + (2 * KIN_PAD)];
    double mag[KIN_MAX_N];
} kin_scratch_t;

static double kin_bits(uint64_t b) {
    double d;
    memcpy(&d, &b, sizeof(d));
    return d;
}

static void kin_load_constants(kin_scratch_t *s) {
    if (s->ready) {
        return;
    }
    for (int i = 0; i < 5; i++) {
        s->lp_b[i] = kin_bits(KIN_LP_B_BITS[i]);
        s->lp_a[i] = kin_bits(KIN_LP_A_BITS[i]);
        s->hp_b[i] = kin_bits(KIN_HP_B_BITS[i]);
        s->hp_a[i] = kin_bits(KIN_HP_A_BITS[i]);
    }
    for (int i = 0; i < 4; i++) {
        s->lp_zi[i] = kin_bits(KIN_LP_ZI_BITS[i]);
        s->hp_zi[i] = kin_bits(KIN_HP_ZI_BITS[i]);
    }
    s->pi = kin_bits(0x400921FB54442D18ULL);
    s->ready = true;
}

/* scipy.signal.lfilter, direct form II transposed, 4th order, with initial state z (updated in place). */
static void kin_lfilter(const double *b, const double *a, const double *x, double *y, int n, double *z) {
    for (int i = 0; i < n; i++) {
        const double xi = x[i];
        const double yi = (b[0] * xi) + z[0];
        z[0] = (b[1] * xi) + z[1] - (a[1] * yi);
        z[1] = (b[2] * xi) + z[2] - (a[2] * yi);
        z[2] = (b[3] * xi) + z[3] - (a[3] * yi);
        z[3] = (b[4] * xi) - (a[4] * yi);
        y[i] = yi;
    }
}

/* scipy.signal.filtfilt(b, a, x) for one column: odd extension by KIN_PAD, forward pass with zi*x0, reversed pass with
 * zi*y_last, then strip the padding. x and out may be the same array. */
static void kin_filtfilt(const double *b, const double *a, const double *zi, const double *x, int n, double *out,
    kin_scratch_t *s) {
    double *ext = s->ext;
    for (int i = 0; i < KIN_PAD; i++) {
        ext[i] = (K_TWO * x[0]) - x[KIN_PAD - i];
        ext[KIN_PAD + n + i] = (K_TWO * x[n - 1]) - x[n - 2 - i];
    }
    memcpy(&ext[KIN_PAD], x, sizeof(double) * (size_t) n);
    const int total = n + (2 * KIN_PAD);

    double z[4];
    for (int i = 0; i < 4; i++) {
        z[i] = zi[i] * ext[0];
    }
    kin_lfilter(b, a, ext, s->fwd, total, z);

    const double y0 = s->fwd[total - 1];
    for (int i = 0; i < total; i++) {
        s->rev[i] = s->fwd[total - 1 - i];
    }
    for (int i = 0; i < 4; i++) {
        z[i] = zi[i] * y0;
    }
    kin_lfilter(b, a, s->rev, s->fwd, total, z);
    for (int i = 0; i < n; i++) {
        out[i] = s->fwd[total - 1 - (KIN_PAD + i)];
    }
}

static double kin_mean(const double *x, int n) {
    double sum = K_ZERO;
    for (int i = 0; i < n; i++) {
        sum += x[i];
    }
    return sum / (double) n;
}

static double kin_std(const double *x, int n) {   /* np.std, ddof 0, two pass */
    const double mean = kin_mean(x, n);
    double acc = K_ZERO;
    for (int i = 0; i < n; i++) {
        const double d = x[i] - mean;
        acc += d * d;
    }
    return sqrt(acc / (double) n);
}

/* scipy.stats.skew(bias=True) / kurtosis(fisher=True, bias=True); NaN when the variance is numerically zero. */
static void kin_moments(const double *x, int n, double *skew, double *kurt) {
    const double mean = kin_mean(x, n);
    double m2 = K_ZERO, m3 = K_ZERO, m4 = K_ZERO;
    for (int i = 0; i < n; i++) {
        const double d = x[i] - mean, d2 = d * d;
        m2 += d2;
        m3 += d2 * d;
        m4 += d2 * d2;
    }
    m2 /= (double) n;
    m3 /= (double) n;
    m4 /= (double) n;
    if (m2 <= ((K_EPS * mean) * (K_EPS * mean))) {
        *skew = KIN_NAN;
        *kurt = KIN_NAN;
        return;
    }
    *skew = m3 / pow(m2, K_ONEHALF);
    *kurt = (m4 / (m2 * m2)) - K_THREE;
}

/* scipy.signal.welch(x, fs=100, nperseg=50): hann (periodic), 50% overlap, constant detrend, density, one sided.
 * Returns the dominant frequency (first argmax) and the natural-log spectral entropy of pxx / sum(pxx). */
static void kin_welch(const double *x, int n, double pi, double *dominant_hz, double *entropy_nats) {
    double window[KIN_NPERSEG], cs[KIN_NPERSEG], sn[KIN_NPERSEG];
    double wsq = K_ZERO;
    for (int j = 0; j < KIN_NPERSEG; j++) {
        window[j] = K_HALF - (K_HALF * cos((K_TWO * pi * (double) j) / (double) KIN_NPERSEG));
        wsq += window[j] * window[j];
        cs[j] = cos((K_TWO * pi * (double) j) / (double) KIN_NPERSEG);
        sn[j] = sin((K_TWO * pi * (double) j) / (double) KIN_NPERSEG);
    }
    const double scale = K_ONE / (K_FS * wsq);
    double pxx[KIN_BINS];
    for (int k = 0; k < KIN_BINS; k++) {
        pxx[k] = K_ZERO;
    }
    const int step = KIN_NPERSEG - KIN_NOVERLAP;
    const int segments = (n - KIN_NOVERLAP) / step;
    for (int sgm = 0; sgm < segments; sgm++) {
        const double *seg = &x[sgm * step];
        const double mean = kin_mean(seg, KIN_NPERSEG);
        double v[KIN_NPERSEG];
        for (int j = 0; j < KIN_NPERSEG; j++) {
            v[j] = (seg[j] - mean) * window[j];
        }
        for (int k = 0; k < KIN_BINS; k++) {
            double re = K_ZERO, im = K_ZERO;
            for (int j = 0; j < KIN_NPERSEG; j++) {
                const int idx = (j * k) % KIN_NPERSEG;
                re += v[j] * cs[idx];
                im -= v[j] * sn[idx];
            }
            double power = ((re * re) + (im * im)) * scale;
            if ((k != 0) && (k != (KIN_BINS - 1))) {
                power *= K_TWO;
            }
            pxx[k] += power;
        }
    }
    for (int k = 0; k < KIN_BINS; k++) {
        pxx[k] /= (double) segments;
    }

    int best = 0;
    double total = K_ZERO;
    for (int k = 0; k < KIN_BINS; k++) {
        if (pxx[k] > pxx[best]) {
            best = k;
        }
        total += pxx[k];
    }
    *dominant_hz = ((double) best * K_FS) / (double) KIN_NPERSEG;

    double p[KIN_BINS], ptotal = K_ZERO;
    for (int k = 0; k < KIN_BINS; k++) {
        p[k] = pxx[k] / total;
        ptotal += p[k];
    }
    double h = K_ZERO;
    for (int k = 0; k < KIN_BINS; k++) {
        const double q = p[k] / ptotal;   /* scipy.stats.entropy renormalises */
        if (isnan(q)) {                   /* all-zero spectrum: 0/0, the reference returns NaN */
            h = KIN_NAN;
            break;
        }
        if (q > K_ZERO) {
            h -= q * log(q);
        }
    }
    *entropy_nats = h;
}

static double kin_corr(const double *x, const double *y, int n) {   /* np.corrcoef(x, y)[0, 1] */
    const double mx = kin_mean(x, n), my = kin_mean(y, n);
    double sxy = K_ZERO, sxx = K_ZERO, syy = K_ZERO;
    for (int i = 0; i < n; i++) {
        const double dx = x[i] - mx, dy = y[i] - my;
        sxy += dx * dy;
        sxx += dx * dx;
        syy += dy * dy;
    }
    if ((sxx == K_ZERO) || (syy == K_ZERO)) {
        return KIN_NAN;
    }
    return sxy / (sqrt(sxx) * sqrt(syy));
}

/* rows: n x 6 floats (ax ay az g, gx gy gz deg/s). out: KIN_FEATURES doubles. Returns 0 on success, -1 on bad n. */
static int kin_features(const float *rows, int n, double *out, kin_scratch_t *s) {
    if ((n < (KIN_NPERSEG + KIN_PAD + 1)) || (n > KIN_MAX_N)) {
        return -1;
    }
    kin_load_constants(s);
    for (int c = 0; c < 6; c++) {
        for (int i = 0; i < n; i++) {
            s->axis[c][i] = (double) rows[(i * 6) + c];
        }
    }
    /* accel: low-pass 5 Hz then high-pass 0.1 Hz; gyro: low-pass only */
    for (int c = 0; c < 3; c++) {
        kin_filtfilt(s->lp_b, s->lp_a, s->lp_zi, s->axis[c], n, s->axis[c], s);
        kin_filtfilt(s->hp_b, s->hp_a, s->hp_zi, s->axis[c], n, s->axis[c], s);
    }
    for (int c = 3; c < 6; c++) {
        kin_filtfilt(s->lp_b, s->lp_a, s->lp_zi, s->axis[c], n, s->axis[c], s);
    }

    /* ---- accel (12) ---- */
    const double *ax = s->axis[0], *ay = s->axis[1], *az = s->axis[2];
    double lo = KIN_INF, hi = -KIN_INF, sma = K_ZERO;
    for (int i = 0; i < n; i++) {
        s->mag[i] = sqrt((ax[i] * ax[i]) + (ay[i] * ay[i]) + (az[i] * az[i]));
        lo = fmin(lo, s->mag[i]);
        hi = fmax(hi, s->mag[i]);
    }
    double sx = K_ZERO, sy = K_ZERO, sz = K_ZERO;
    for (int i = 0; i < n; i++) {
        sx += fabs(ax[i]);
        sy += fabs(ay[i]);
        sz += fabs(az[i]);
    }
    sma = (sx + sy + sz) / (double) n;
    double dom, ent, skew, kurt;
    kin_welch(s->mag, n, s->pi, &dom, &ent);
    kin_moments(ax, n, &skew, &kurt);
    out[0] = kin_mean(ax, n);
    out[1] = kin_mean(ay, n);
    out[2] = kin_mean(az, n);
    out[3] = kin_std(ax, n);
    out[4] = kin_std(ay, n);
    out[5] = kin_std(az, n);
    out[6] = hi - lo;
    out[7] = sma;
    out[8] = dom;
    out[9] = ent;
    out[10] = skew;
    out[11] = kurt;

    /* ---- gyro (19) ---- */
    const double *gx = s->axis[3], *gy = s->axis[4], *gz = s->axis[5];
    double *g = &out[KIN_ACCEL_FEATURES];
    for (int i = 0; i < n; i++) {
        s->mag[i] = sqrt((gx[i] * gx[i]) + (gy[i] * gy[i]) + (gz[i] * gz[i]));
    }
    const double *gs[3] = { gx, gy, gz };
    for (int c = 0; c < 3; c++) {
        g[c] = kin_mean(gs[c], n);
        g[3 + c] = kin_std(gs[c], n);
        double cl = KIN_INF, ch = -KIN_INF;
        for (int i = 0; i < n; i++) {
            cl = fmin(cl, gs[c][i]);
            ch = fmax(ch, gs[c][i]);
        }
        g[6 + c] = ch - cl;
    }
    double jerk = K_ZERO, energy = K_ZERO;
    for (int i = 0; i < n; i++) {
        const double jx = (i == 0) ? K_ZERO : (gx[i] - gx[i - 1]);   /* np.diff(prepend=first) */
        const double jy = (i == 0) ? K_ZERO : (gy[i] - gy[i - 1]);
        const double jz = (i == 0) ? K_ZERO : (gz[i] - gz[i - 1]);
        jerk += sqrt((jx * jx) + (jy * jy) + (jz * jz));
        energy += s->mag[i] * s->mag[i];
    }
    kin_welch(s->mag, n, s->pi, &dom, &ent);
    int crossings = 0;
    for (int i = 1; i < n; i++) {
        crossings += (signbit(s->mag[i]) != 0) != (signbit(s->mag[i - 1]) != 0);
    }
    kin_moments(gx, n, &skew, &kurt);
    g[9] = jerk / (double) n;
    g[10] = energy / (double) n;
    g[11] = dom;
    g[12] = ent;
    g[13] = (double) crossings / (double) n;
    g[14] = skew;
    g[15] = kurt;
    g[16] = kin_corr(gx, gy, n);
    g[17] = kin_corr(gy, gz, n);
    g[18] = kin_corr(gx, gz, n);
    return 0;
}

#endif /* KIN_FEATURES_CORE_H */
