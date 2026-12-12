/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (C) 2026 Sarama
 *
 * kin: the kinematic-pipeline IMU feature extractor (kin_features_core.h) for MicroPython.
 *   kin.features_raw(rows) -> bytes of 31 little-endian doubles (full precision, used for parity checks)
 *   kin.features(rows)     -> tuple of 31 floats (MicroPython floats are 32-bit)
 * rows: n x 6 float32 (ax ay az in g, gx gy gz in deg/s) at 100 Hz, 66 <= n <= 512 (the reference window is 200).
 */

#include <string.h>

#include "py/obj.h"
#include "py/objstr.h"
#include "py/runtime.h"

#include "kin_features_core.h"

static kin_scratch_t kin_scratch;

static int kin_compute(mp_obj_t rows_in, double *out) {
    mp_buffer_info_t bufinfo;
    mp_get_buffer_raise(rows_in, &bufinfo, MP_BUFFER_READ);
    const size_t row_bytes = 6 * sizeof(float);
    if ((bufinfo.len < row_bytes) || ((bufinfo.len % row_bytes) != 0)) {
        mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("rows must be n x 6 float32"));
    }
    const int n = (int) (bufinfo.len / row_bytes);
    float *rows = m_new(float, (size_t) n * 6);          /* aligned copy: a memoryview slice may not be */
    memcpy(rows, bufinfo.buf, bufinfo.len);
    const int status = kin_features(rows, n, out, &kin_scratch);
    m_del(float, rows, (size_t) n * 6);
    if (status != 0) {
        mp_raise_msg(&mp_type_ValueError, MP_ERROR_TEXT("kin needs 66 to 512 rows"));
    }
    return n;
}

static mp_obj_t py_kin_features_raw(mp_obj_t rows_in) {
    double out[KIN_FEATURES];
    kin_compute(rows_in, out);
    return mp_obj_new_bytes((const byte *) out, sizeof(out));
}
static MP_DEFINE_CONST_FUN_OBJ_1(py_kin_features_raw_obj, py_kin_features_raw);

static mp_obj_t py_kin_features(mp_obj_t rows_in) {
    double out[KIN_FEATURES];
    kin_compute(rows_in, out);
    mp_obj_t items[KIN_FEATURES];
    for (int i = 0; i < KIN_FEATURES; i++) {
        items[i] = mp_obj_new_float((mp_float_t) out[i]);
    }
    return mp_obj_new_tuple(KIN_FEATURES, items);
}
static MP_DEFINE_CONST_FUN_OBJ_1(py_kin_features_obj, py_kin_features);

static const mp_rom_map_elem_t kin_module_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_kin) },
    { MP_ROM_QSTR(MP_QSTR_features), MP_ROM_PTR(&py_kin_features_obj) },
    { MP_ROM_QSTR(MP_QSTR_features_raw), MP_ROM_PTR(&py_kin_features_raw_obj) },
};

static MP_DEFINE_CONST_DICT(kin_module_globals, kin_module_globals_table);

const mp_obj_module_t kin_user_cmodule = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *) &kin_module_globals,
};

MP_REGISTER_MODULE(MP_QSTR_kin, kin_user_cmodule);
