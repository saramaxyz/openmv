/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (C) 2026 Sarama
 *
 * IMU feature helpers for Sarama firmware (step counting).
 *
 * imu_features.count_steps(ax, ay, az, sr=100, threshold=4.0, min_distance=33)
 *
 * ax/ay/az are equal-length acceleration sequences in m/s^2: ulab ndarray,
 * array.array (h/H/i/I/l/L/f/d), list or tuple. If lengths differ the shortest wins.
 * Returns the number of steps (int). Runs in one pass with no allocation.
 *
 * Algorithm matches the old Python fallback (firmware/src/imu_features.py):
 * |a| -> EMA(alpha=0.35) -> minus gravity -> peaks >= threshold, at least
 * min_distance samples apart. `sr` is accepted for API compatibility only;
 * callers scale min_distance to their sample rate.
 */

#include <math.h>
#include <stdint.h>

#include "py/obj.h"
#include "py/objarray.h"
#include "py/runtime.h"

#define IMUF_GRAVITY_MS2    (9.80665f)
#define IMUF_EMA_ALPHA      (0.35f)

typedef struct {
    const void *p;      // mp_obj_t items if type == 0, else raw buffer
    size_t len;
    char type;          // 0 = list/tuple, else buffer typecode
} imuf_seq_t;

static void imuf_seq_init(imuf_seq_t *s, mp_obj_t obj) {
    if (mp_obj_is_type(obj, &mp_type_list) || mp_obj_is_type(obj, &mp_type_tuple)) {
        mp_obj_t *items;
        mp_obj_get_array(obj, &s->len, &items);
        s->p = items;
        s->type = 0;
        return;
    }

    mp_buffer_info_t bufinfo;
    mp_get_buffer_raise(obj, &bufinfo, MP_BUFFER_READ);
    s->type = bufinfo.typecode;
    s->p = bufinfo.buf;
    switch (s->type) {
        case 'h': case 'H':
            s->len = bufinfo.len / 2;
            break;
        case 'i': case 'I': case 'l': case 'L': case 'f':
            s->len = bufinfo.len / 4;
            break;
        case 'd':
            s->len = bufinfo.len / 8;
            break;
        default:
            mp_raise_TypeError(MP_ERROR_TEXT("unsupported buffer type"));
    }
}

static float imuf_seq_get(const imuf_seq_t *s, size_t i) {
    switch (s->type) {
        case 0:  return mp_obj_get_float_to_f(((const mp_obj_t *) s->p)[i]);
        case 'h': return ((const int16_t *) s->p)[i];
        case 'H': return ((const uint16_t *) s->p)[i];
        case 'i': case 'l': return ((const int32_t *) s->p)[i];
        case 'I': case 'L': return ((const uint32_t *) s->p)[i];
        case 'f': return ((const float *) s->p)[i];
        default:  return (float) ((const double *) s->p)[i];
    }
}

static mp_obj_t py_imu_features_count_steps(size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args) {
    enum { ARG_ax, ARG_ay, ARG_az, ARG_sr, ARG_threshold, ARG_min_distance };
    static const mp_arg_t allowed_args[] = {
        { MP_QSTR_ax, MP_ARG_REQUIRED | MP_ARG_OBJ, { .u_obj = MP_OBJ_NULL } },
        { MP_QSTR_ay, MP_ARG_REQUIRED | MP_ARG_OBJ, { .u_obj = MP_OBJ_NULL } },
        { MP_QSTR_az, MP_ARG_REQUIRED | MP_ARG_OBJ, { .u_obj = MP_OBJ_NULL } },
        { MP_QSTR_sr, MP_ARG_INT, { .u_int = 100 } },
        { MP_QSTR_threshold, MP_ARG_OBJ, { .u_obj = mp_const_none } },
        { MP_QSTR_min_distance, MP_ARG_INT, { .u_int = 33 } },
    };
    mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
    mp_arg_parse_all(n_args, pos_args, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

    imuf_seq_t x, y, z;
    imuf_seq_init(&x, args[ARG_ax].u_obj);
    imuf_seq_init(&y, args[ARG_ay].u_obj);
    imuf_seq_init(&z, args[ARG_az].u_obj);

    size_t n = MIN(x.len, MIN(y.len, z.len));
    float threshold = (args[ARG_threshold].u_obj == mp_const_none) ? 4.0f
        : mp_obj_get_float_to_f(args[ARG_threshold].u_obj);
    mp_int_t min_distance = args[ARG_min_distance].u_int;

    mp_int_t steps = 0;
    mp_int_t last_peak = -min_distance;
    float ema = 0.0f;
    float m2 = 0.0f, m1 = 0.0f, m0 = 0.0f;  // filtered |a|-g at i-2, i-1, i

    for (size_t i = 0; i < n; i++) {
        float ax = imuf_seq_get(&x, i);
        float ay = imuf_seq_get(&y, i);
        float az = imuf_seq_get(&z, i);
        float mag = sqrtf((ax * ax) + (ay * ay) + (az * az));
        ema = (i == 0) ? mag : ((IMUF_EMA_ALPHA * mag) + ((1.0f - IMUF_EMA_ALPHA) * ema));
        m2 = m1;
        m1 = m0;
        m0 = ema - IMUF_GRAVITY_MS2;

        // Sample i-1 is a peak once its right neighbour (i) is known.
        mp_int_t p = (mp_int_t) i - 1;
        if (i >= 2 && m1 >= threshold && m1 >= m2 && m1 > m0 && (p - last_peak) >= min_distance) {
            steps++;
            last_peak = p;
        }
    }

    return mp_obj_new_int(steps);
}
static MP_DEFINE_CONST_FUN_OBJ_KW(py_imu_features_count_steps_obj, 0, py_imu_features_count_steps);

static const mp_rom_map_elem_t imu_features_module_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_imu_features) },
    { MP_ROM_QSTR(MP_QSTR_count_steps), MP_ROM_PTR(&py_imu_features_count_steps_obj) },
};

static MP_DEFINE_CONST_DICT(imu_features_module_globals, imu_features_module_globals_table);

const mp_obj_module_t imu_features_user_cmodule = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *) &imu_features_module_globals,
};

MP_REGISTER_MODULE(MP_QSTR_imu_features, imu_features_user_cmodule);
