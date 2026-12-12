/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (C) 2026 Sarama
 *
 * Port of bioacoustic-pipeline segmenter.py EnergyDetector (th_dB -30, smoothen 15 ms, min_dur 50 ms), MicroPython
 * free so it is unit-tested on the host (firmware/tests/c/run_bark_segmenter_core_test.py).
 *
 * As in the reference: remove the clip mean; energy = x^2 (x in [-1, 1)); centred box mean of `smooth` samples
 * (numpy convolve mode='same': window [i - smooth/2, i + (smooth-1)/2], zero padded); active where
 * 10*log10(energy + 1e-10) >= th_db; drop runs shorter than `min_len`; drop runs touching either end of the clip
 * (_filter_truncated: a bark cut off by the window is not a whole bark). Single precision only.
 */
#ifndef BARK_SEGMENTER_CORE_H
#define BARK_SEGMENTER_CORE_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#define SEG_EPS         (1.0e-10f)
#define SEG_REBUILD     (1024u)   /* rebuild the running window sum this often so float drift stays bounded */

/*
 * pcm: n int16 samples. energy: caller scratch of n floats. starts/ends: up to max_out spans (end exclusive).
 * *mean_out receives the clip mean in int16 units so the caller can remove the same DC from a span.
 * Returns the number of spans written.
 */
static uint32_t bark_energy_segments(const int16_t *pcm, uint32_t n, float th_db, uint32_t smooth, uint32_t min_len,
    float *energy, uint32_t *starts, uint32_t *ends, uint32_t max_out, float *mean_out) {
    *mean_out = 0.0f;
    if ((n == 0) || (smooth == 0)) {
        return 0;
    }
    int64_t total = 0;
    for (uint32_t i = 0; i < n; i++) {
        total += pcm[i];
    }
    const float mean = (float) total / (float) n;
    *mean_out = mean;
    for (uint32_t i = 0; i < n; i++) {
        const float x = ((float) pcm[i] - mean) / 32768.0f;
        energy[i] = x * x;
    }

    const int32_t before = (int32_t) (smooth / 2), after = (int32_t) ((smooth - 1) / 2);
    const float threshold = (powf(10.0f, th_db / 10.0f) - SEG_EPS) * (float) smooth;   /* compare window sum, not mean */

    float sum = 0.0f;
    uint32_t count = 0, run_start = 0;
    bool active = false;
    for (uint32_t o = 0; o < n; o++) {
        if ((o % SEG_REBUILD) == 0) {
            sum = 0.0f;
            for (int32_t j = (int32_t) o - before; j <= (int32_t) o + after; j++) {
                if ((j >= 0) && (j < (int32_t) n)) {
                    sum += energy[j];
                }
            }
        } else {
            const int32_t incoming = (int32_t) o + after, outgoing = (int32_t) o - before - 1;
            if (incoming < (int32_t) n) {
                sum += energy[incoming];
            }
            if (outgoing >= 0) {
                sum -= energy[outgoing];
            }
        }

        const bool on = sum >= threshold;
        if (on && !active) {
            active = true;
            run_start = o;
        } else if (!on && active) {
            active = false;
            /* a run that started at sample 0 touches the clip start: _filter_truncated drops it */
            if ((run_start > 0) && ((o - run_start) >= min_len) && (count < max_out)) {
                starts[count] = run_start;
                ends[count] = o;
                count++;
            }
        }
    }
    /* a run still active at the end touches the clip end: dropped */
    return count;
}

#endif /* BARK_SEGMENTER_CORE_H */
