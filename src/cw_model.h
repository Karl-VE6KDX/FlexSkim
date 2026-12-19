// SPDX-License-Identifier: GPL-3.0-or-later
/// @file cw_model.h
/// @brief Runs the DeepCW neural Morse model (third_party/deepcw, MIT) with ONNX Runtime, loaded at run time.
///
/// Input: [batch, 1, T, 3] float, normalised spectrogram strips (see cw.c). Output: [batch, (T-1)/2+1, 42] logits
/// (41 characters + blank). ONNX Runtime is found next to the program (onnxruntime.dll / libonnxruntime.so.1) or on
/// the system; without it CW decoding is off and cw_model_error() says why.
#ifndef FLEXSKIM_CW_MODEL_H
#define FLEXSKIM_CW_MODEL_H

#include <stdbool.h>
#include <stddef.h>

#define CW_MODEL_CLASSES 42
#define CW_MODEL_BLANK 41
#define CW_MODEL_BINS 3

/// Characters of the model's classes 0..40 (class 40 is a space; 41 is the CTC blank).
extern const char cw_model_chars[41];

/// Loads ONNX Runtime and the built-in model. Safe to call more than once. Returns 0 or -1 (see cw_model_error).
int cw_model_init(void);
bool cw_model_ready(void);
const char *cw_model_error(void);
/// ONNX Runtime version string, "" if not loaded.
const char *cw_model_ort_version(void);

/// Runs a batch. in: batch*T*3 floats. out: batch*cw_model_out_len(T)*42 floats (logits). Thread-safe.
int cw_model_run(const float *in, int batch, int T, float *out);
static inline int cw_model_out_len(int T) { return (T - 1) / 2 + 1; }

#endif // FLEXSKIM_CW_MODEL_H
