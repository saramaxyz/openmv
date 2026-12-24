/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (C) 2026 Sarama
 *
 * StandardScaler + RandomForest evaluator for the kinematic-pipeline model, MicroPython free so it is unit-tested on the
 * host against scikit-learn (firmware/tests/c/run_kin_rf_core_test.py). Blob layout: firmware/scripts/kin_rf_export.py.
 * Exact where it matters: the scaler runs in double and the result is cast to float32 before the float32 thresholds, the
 * forest sums each tree's class distribution in double in tree order, and the class is the first argmax.
 * No unsuffixed floating literals (the firmware builds with -fsingle-precision-constant).
 */
#ifndef KIN_RF_CORE_H
#define KIN_RF_CORE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define KRF_NODE_BYTES   (10)
#define KRF_MAX_CLASSES  (8)
#define KRF_MAX_FEATURES (64)
#define KRF_LEAF         (0xFF)

typedef struct {
    uint16_t trees;
    uint8_t classes, features;
    uint16_t dists;
    uint32_t total_nodes;
    const uint8_t *scaler;     /* features x f64 mean, features x f64 scale */
    const uint8_t *dist_table; /* dists x classes x f64 */
    const uint8_t *offsets;    /* trees x u32 */
    const uint8_t *nodes;      /* total_nodes x 10 bytes */
} krf_model_t;

static uint16_t krf_u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, sizeof(v)); return v; }
static uint32_t krf_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, sizeof(v)); return v; }
static float krf_f32(const uint8_t *p) { float v; memcpy(&v, p, sizeof(v)); return v; }
static double krf_f64(const uint8_t *p) { double v; memcpy(&v, p, sizeof(v)); return v; }

/* Parse and bounds-check the blob. Returns false if it is not a valid KRF1 blob. */
static bool krf_open(const uint8_t *blob, size_t len, krf_model_t *m) {
    if ((len < 16) || (memcmp(blob, "KRF1", 4) != 0)) {
        return false;
    }
    m->trees = krf_u16(blob + 4);
    m->classes = blob[6];
    m->features = blob[7];
    m->dists = krf_u16(blob + 8);
    m->total_nodes = krf_u32(blob + 12);
    if ((m->classes == 0) || (m->classes > KRF_MAX_CLASSES) || (m->features == 0) || (m->features > KRF_MAX_FEATURES)) {
        return false;
    }
    const size_t scaler = (size_t) m->features * 2 * 8;
    const size_t dists = (size_t) m->dists * m->classes * 8;
    const size_t offsets = (size_t) m->trees * 4;
    const size_t nodes = (size_t) m->total_nodes * KRF_NODE_BYTES;
    if (len != (16 + scaler + dists + offsets + nodes)) {
        return false;
    }
    m->scaler = blob + 16;
    m->dist_table = m->scaler + scaler;
    m->offsets = m->dist_table + dists;
    m->nodes = m->offsets + offsets;
    return true;
}

/* features: m->features doubles (NaN is treated as 0). proba: m->classes doubles. Returns the predicted class or -1. */
static int krf_predict(const krf_model_t *m, const double *features, double *proba) {
    float x[KRF_MAX_FEATURES];
    for (int f = 0; f < m->features; f++) {
        double v = features[f];
        if (v != v) {
            v = (double) 0.0f;
        }
        const double mean = krf_f64(m->scaler + ((size_t) f * 8));
        const double scale = krf_f64(m->scaler + ((size_t) (m->features + f) * 8));
        x[f] = (float) ((v - mean) / scale);
    }
    for (int c = 0; c < m->classes; c++) {
        proba[c] = (double) 0.0f;
    }
    for (uint16_t t = 0; t < m->trees; t++) {
        const uint8_t *tree = m->nodes + ((size_t) krf_u32(m->offsets + ((size_t) t * 4)) * KRF_NODE_BYTES);
        uint32_t i = 0;
        for (;;) {
            const uint8_t *node = tree + ((size_t) i * KRF_NODE_BYTES);
            if (node[0] == KRF_LEAF) {
                if (node[1] != KRF_LEAF) {
                    proba[node[1]] += (double) 1.0f;
                } else {
                    const uint32_t k = (uint32_t) krf_u16(node + 6) | ((uint32_t) krf_u16(node + 8) << 16);
                    for (int c = 0; c < m->classes; c++) {
                        proba[c] += krf_f64(m->dist_table + (((size_t) k * m->classes + (size_t) c) * 8));
                    }
                }
                break;
            }
            i = (x[node[0]] <= krf_f32(node + 2)) ? krf_u16(node + 6) : krf_u16(node + 8);
        }
    }
    int best = 0;
    for (int c = 0; c < m->classes; c++) {
        proba[c] /= (double) m->trees;
        if (proba[c] > proba[best]) {
            best = c;
        }
    }
    return best;
}

#endif /* KIN_RF_CORE_H */
