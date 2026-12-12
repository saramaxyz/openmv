/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (C) 2026 Sarama
 *
 * librosa-exact 80-float bark feature (mean/std/max/min of 20 MFCCs) for the emotion KNN, with no MicroPython
 * dependency so the same source is unit-tested on the host against librosa.
 *
 * The KNN (bioacoustic-pipeline context-KNN-n5.pkl) was fit on features from audio resampled to 44.1 kHz with
 * librosa.feature.melspectrogram(n_fft=2205, hop=441, fmax=8000) -> power_to_db -> mfcc(20). Here the same
 * recipe runs natively at 16 kHz: Hann(800) frames (the same 50 ms / 20 Hz bins) zero-padded to a 1024-point
 * FFT (CMSIS needs a power of two), Slaney mel filters built on that grid, mel power scaled by
 * (2205/800)^2 * (800/1024) to land on the original level, 10*log10 with an amin of 1e-10 and an 80 dB floor
 * relative to the loudest cell (librosa power_to_db top_db), then an orthonormal DCT-II. Frames are centred
 * (400 zero samples each side), so frame count is 1 + n/160, as in librosa.
 * Validated by firmware/scripts/emotion_features_channel.py (device vs librosa) and
 * firmware/tests/c/run_mfcc_knn_core_test.py (host build vs librosa).
 */
#ifndef MFCC_KNN_CORE_H
#define MFCC_KNN_CORE_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <arm_math.h>

#ifndef M_PI
#define M_PI (3.14159265358979323846)
#endif

#define KNN_SR              (16000)
#define KNN_WIN             (800)
#define KNN_HOP             (160)
#define KNN_FFT             (1024)
#define KNN_BINS            ((KNN_FFT / 2) + 1)
#define KNN_MELS            (128)
#define KNN_COEFFS          (20)
#define KNN_FEATURES        (KNN_COEFFS * 4)
#define KNN_FMAX_HZ         (8000.0f)
#define KNN_TOP_DB          (80.0f)
#define KNN_AMIN            (1.0e-10f)
#define KNN_POWER_GAIN      ((2205.0f * 2205.0f) / (800.0f * 800.0f) * (800.0f / 1024.0f))
#define KNN_MAX_TAPS        (4096)
#define KNN_MAX_SAMPLES     (KNN_SR * 4)   /* log-mel matrix is frames x 128 floats: 4 s is ~205 KB */

typedef struct {
    bool ready;
    uint16_t start[KNN_MELS];
    uint16_t count[KNN_MELS];
    uint16_t offset[KNN_MELS];
    float taps[KNN_MAX_TAPS];
    float window[KNN_WIN];
    float dct[KNN_COEFFS][KNN_MELS];
    float fft_in[KNN_FFT];
    float fft_out[KNN_FFT];
    float power[KNN_BINS];
    arm_rfft_fast_instance_f32 rfft;
} knn_plan_t;

/* Slaney mel scale (librosa htk=False): linear below 1 kHz, log above. Single precision: the M55 FPU is float-only
 * and the build forbids implicit double promotion. */
#define KNN_F_SP        (200.0f / 3.0f)
#define KNN_MIN_LOG_HZ  (1000.0f)
#define KNN_MIN_LOG_MEL (KNN_MIN_LOG_HZ / KNN_F_SP)
#define KNN_LOGSTEP     (logf(6.4f) / 27.0f)
#define KNN_PIF         (3.14159265358979323846f)

static float knn_hz_to_mel(float hz) {
    float mel = hz / KNN_F_SP;
    if (hz >= KNN_MIN_LOG_HZ) {
        mel = KNN_MIN_LOG_MEL + logf(hz / KNN_MIN_LOG_HZ) / KNN_LOGSTEP;
    }
    return mel;
}

static float knn_mel_to_hz(float mel) {
    float hz = KNN_F_SP * mel;
    if (mel >= KNN_MIN_LOG_MEL) {
        hz = KNN_MIN_LOG_HZ * expf(KNN_LOGSTEP * (mel - KNN_MIN_LOG_MEL));
    }
    return hz;
}

/* librosa.filters.mel(sr=16000, n_fft=1024, n_mels=128, fmin=0, fmax=8000, htk=False, norm='slaney'), sparse. */
static bool knn_plan_init(knn_plan_t *plan) {
    if (plan->ready) {
        return true;
    }
    memset(plan, 0, sizeof(*plan));

    float mel_f[KNN_MELS + 2];
    const float mel_lo = knn_hz_to_mel(0.0f), mel_hi = knn_hz_to_mel(KNN_FMAX_HZ);
    for (int i = 0; i < KNN_MELS + 2; i++) {
        mel_f[i] = knn_mel_to_hz(mel_lo + (mel_hi - mel_lo) * (float) i / (float) (KNN_MELS + 1));
    }

    uint32_t used = 0;
    for (int m = 0; m < KNN_MELS; m++) {
        const float enorm = 2.0f / (mel_f[m + 2] - mel_f[m]);
        const float up = mel_f[m + 1] - mel_f[m], down = mel_f[m + 2] - mel_f[m + 1];
        int first = -1, last = -1;
        float weights[KNN_BINS];
        for (int k = 0; k < KNN_BINS; k++) {
            const float f = (float) k * (float) KNN_SR / (float) KNN_FFT;
            const float w = fminf((f - mel_f[m]) / up, (mel_f[m + 2] - f) / down);
            weights[k] = (w > 0.0f) ? (w * enorm) : 0.0f;
            if (weights[k] > 0.0f) {
                if (first < 0) {
                    first = k;
                }
                last = k;
            }
        }
        plan->offset[m] = (uint16_t) used;
        plan->start[m] = (first < 0) ? 0 : (uint16_t) first;
        plan->count[m] = (first < 0) ? 0 : (uint16_t) (last - first + 1);
        if (used + plan->count[m] > KNN_MAX_TAPS) {
            return false;
        }
        for (int j = 0; j < plan->count[m]; j++) {
            plan->taps[used++] = weights[first + j];
        }
    }

    for (int i = 0; i < KNN_WIN; i++) {
        plan->window[i] = 0.5f - 0.5f * cosf(2.0f * KNN_PIF * (float) i / (float) KNN_WIN);   /* periodic Hann */
    }

    for (int k = 0; k < KNN_COEFFS; k++) {
        const float scale = (k == 0) ? sqrtf(1.0f / (float) KNN_MELS) : sqrtf(2.0f / (float) KNN_MELS);
        for (int n = 0; n < KNN_MELS; n++) {
            plan->dct[k][n] = scale * cosf((KNN_PIF / (float) KNN_MELS) * ((float) n + 0.5f) * (float) k);
        }
    }

    if (arm_rfft_fast_init_f32(&plan->rfft, KNN_FFT) != ARM_MATH_SUCCESS) {
        return false;
    }
    plan->ready = true;
    return true;
}

/*
 * pcm: n int16 mono 16 kHz samples (400 <= n <= KNN_MAX_SAMPLES). logmel: caller scratch of frames*KNN_MELS floats,
 * frames = knn_frame_count(n). out: KNN_FEATURES floats = [mean(20), std(20), max(20), min(20)].
 */
static inline uint32_t knn_frame_count(uint32_t n) {
    return 1 + (n / KNN_HOP);
}

static void knn_features_compute(knn_plan_t *plan, const int16_t *pcm, uint32_t n, float *logmel, float *out) {
    const uint32_t frames = knn_frame_count(n);
    float max_db = -INFINITY;

    for (uint32_t f = 0; f < frames; f++) {
        const int32_t first = (int32_t) (f * KNN_HOP) - (KNN_WIN / 2);
        for (int i = 0; i < KNN_WIN; i++) {
            const int32_t idx = first + i;
            plan->fft_in[i] = ((idx >= 0) && (idx < (int32_t) n)) ? ((float) pcm[idx] / 32768.0f) * plan->window[i] : 0.0f;
        }
        memset(&plan->fft_in[KNN_WIN], 0, sizeof(float) * (KNN_FFT - KNN_WIN));
        arm_rfft_fast_f32(&plan->rfft, plan->fft_in, plan->fft_out, 0);

        plan->power[0] = plan->fft_out[0] * plan->fft_out[0];
        for (int k = 1; k < KNN_FFT / 2; k++) {
            const float re = plan->fft_out[2 * k], im = plan->fft_out[(2 * k) + 1];
            plan->power[k] = (re * re) + (im * im);
        }
        plan->power[KNN_FFT / 2] = plan->fft_out[1] * plan->fft_out[1];

        float *row = &logmel[(size_t) f * KNN_MELS];
        for (int m = 0; m < KNN_MELS; m++) {
            float energy = 0.0f;
            const float *taps = &plan->taps[plan->offset[m]];
            const float *p = &plan->power[plan->start[m]];
            for (int j = 0; j < plan->count[m]; j++) {
                energy += taps[j] * p[j];
            }
            const float db = 10.0f * log10f(fmaxf(KNN_AMIN, energy * KNN_POWER_GAIN));
            row[m] = db;
            if (db > max_db) {
                max_db = db;
            }
        }
    }

    const float floor_db = max_db - KNN_TOP_DB;   /* librosa power_to_db(top_db=80): relative to the loudest cell */
    float sum[KNN_COEFFS], sumsq[KNN_COEFFS], hi[KNN_COEFFS], lo[KNN_COEFFS];
    for (int k = 0; k < KNN_COEFFS; k++) {
        sum[k] = sumsq[k] = 0.0f;
        hi[k] = -INFINITY;
        lo[k] = INFINITY;
    }
    for (uint32_t f = 0; f < frames; f++) {
        float *row = &logmel[(size_t) f * KNN_MELS];
        for (int m = 0; m < KNN_MELS; m++) {
            if (row[m] < floor_db) {
                row[m] = floor_db;
            }
        }
        for (int k = 0; k < KNN_COEFFS; k++) {
            float v = 0.0f;
            for (int m = 0; m < KNN_MELS; m++) {
                v += plan->dct[k][m] * row[m];
            }
            sum[k] += v;
            sumsq[k] += v * v;
            if (v > hi[k]) {
                hi[k] = v;
            }
            if (v < lo[k]) {
                lo[k] = v;
            }
        }
    }
    const float inv = 1.0f / (float) frames;
    for (int k = 0; k < KNN_COEFFS; k++) {
        const float mean = sum[k] * inv;
        float var = (sumsq[k] * inv) - (mean * mean);
        if (var < 0.0f) {
            var = 0.0f;
        }
        out[k] = mean;
        out[KNN_COEFFS + k] = sqrtf(var);
        out[(2 * KNN_COEFFS) + k] = hi[k];
        out[(3 * KNN_COEFFS) + k] = lo[k];
    }
}

#endif /* MFCC_KNN_CORE_H */
