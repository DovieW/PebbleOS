/* SPDX-FileCopyrightText: 2026 Dovie Weinstock */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#define MIC_PAIR_FRAMES 320U

//! Zero-initialize for each capture. Channel zero is the mono driver's normal input.
typedef struct {
  uint8_t channel;
  uint8_t protect;
  uint8_t window;
  uint8_t matches;
  uint8_t recovery;
  uint8_t flat;
  uint8_t quiet_delay;
  uint8_t shared;
  uint8_t contact;
  uint8_t clear;
  uint8_t bypass;
} MicPair;

//! Select a mono input for one 20 ms period of interleaved 16 kHz PCM on SysWorkq.
void mic_pair_select(MicPair *state, const int16_t *stereo, int16_t *mono);
