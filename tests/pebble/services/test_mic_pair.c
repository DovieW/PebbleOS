/* SPDX-FileCopyrightText: 2026 Dovie Weinstock */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdbool.h>
#include <string.h>

#include <clar.h>
#include <services/mic_manager/mic_pair.h>

static int16_t s_stereo[2 * MIC_PAIR_FRAMES];
static int16_t s_out[MIC_PAIR_FRAMES];

static int prv_sine(unsigned i) {
  static const int16_t s_sine[] = {
    0,  6,  12, 18, 24, 30, 36, 41, 45, 49, 53, 56, 59, 61, 63, 64,
    64, 64, 63, 61, 59, 56, 53, 49, 45, 41, 36, 30, 24, 18, 12, 6,
  };
  return (i % 64 < 32 ? 1 : -1) * s_sine[i % 32];
}

// Correlated 250 Hz fundamentals. The open port also carries 1.5 kHz.
static void prv_voice(unsigned open) {
  for (unsigned i = 0; i < MIC_PAIR_FRAMES; ++i) {
    const int low = prv_sine(i);
    const int mid = prv_sine(6 * i);
    s_stereo[2 * i + open] = 2 * low + mid;
    s_stereo[2 * i + 1 - open] = low / 2;
  }
}

static void prv_assert_lane(unsigned lane, unsigned start) {
  for (unsigned i = start; i < MIC_PAIR_FRAMES; ++i) {
    cl_assert_equal_i(s_stereo[2 * i + lane], s_out[i]);
  }
}

void test_mic_pair__preserve_primary_and_clear_input_through_pauses(void) {
  MicPair state = {};
  prv_voice(0);
  mic_pair_select(&state, s_stereo, s_out);
  prv_assert_lane(0, 0);
  prv_voice(1);
  for (int i = 0; i < 16; ++i) {
    mic_pair_select(&state, s_stereo, s_out);
    prv_assert_lane(0, 0);
  }
}

void test_mic_pair__three_related_frames_switch_then_primary_recovers(void) {
  MicPair state = {};
  prv_voice(1);
  mic_pair_select(&state, s_stereo, s_out);
  prv_assert_lane(0, 0);
  mic_pair_select(&state, s_stereo, s_out);
  prv_assert_lane(0, 0);
  mic_pair_select(&state, s_stereo, s_out);
  cl_assert_equal_i(1, state.channel);
  for (int i = 0; i < 80; ++i) {
    cl_assert_equal_i((s_stereo[2 * i] * (80 - i) + s_stereo[2 * i + 1] * i) / 80, s_out[i]);
  }
  prv_assert_lane(1, 80);
  mic_pair_select(&state, s_stereo, s_out);
  prv_assert_lane(1, 0);
  prv_voice(0);
  mic_pair_select(&state, s_stereo, s_out);
  prv_assert_lane(1, 0);
  mic_pair_select(&state, s_stereo, s_out);
  prv_assert_lane(0, 80);
  cl_assert_equal_i(0, state.channel);
}

void test_mic_pair__two_transients_cannot_switch_a_later_word(void) {
  MicPair state = {};
  prv_voice(1);
  mic_pair_select(&state, s_stereo, s_out);
  mic_pair_select(&state, s_stereo, s_out);
  for (unsigned i = 0; i < 2 * MIC_PAIR_FRAMES; ++i)
    s_stereo[i] = 0;
  for (int i = 0; i < 16; ++i)
    mic_pair_select(&state, s_stereo, s_out);
  prv_voice(1);
  mic_pair_select(&state, s_stereo, s_out);
  prv_assert_lane(0, 0);
}

void test_mic_pair__amplitude_alone_cannot_cause_a_switch(void) {
  MicPair state = {};
  prv_voice(1);
  for (unsigned i = 0; i < MIC_PAIR_FRAMES; ++i) {
    s_stereo[2 * i] = s_stereo[2 * i + 1] / 16;
    s_stereo[2 * i + 1] = 16 * s_stereo[2 * i];
  }
  for (int i = 0; i < 20; ++i) {
    mic_pair_select(&state, s_stereo, s_out);
    prv_assert_lane(0, 0);
  }
}

void test_mic_pair__different_harmonics_at_similar_volume_keep_the_primary(void) {
  MicPair state = {};
  prv_voice(1);
  for (unsigned i = 0; i < MIC_PAIR_FRAMES; ++i) {
    s_stereo[2 * i] *= 3;
  }
  for (int i = 0; i < 20; ++i) {
    mic_pair_select(&state, s_stereo, s_out);
    prv_assert_lane(0, 0);
  }
}

void test_mic_pair__stuck_primary_requires_five_periods_and_a_usable_spare(void) {
  for (unsigned variant = 0; variant < 2; ++variant) {
    MicPair state = {};
    prv_voice(1);
    for (unsigned i = 0; i < MIC_PAIR_FRAMES; ++i) {
      s_stereo[2 * i] = variant ? INT16_MAX : 0;
    }
    for (int i = 0; i < 4; ++i) {
      mic_pair_select(&state, s_stereo, s_out);
      prv_assert_lane(0, 0);
    }
    mic_pair_select(&state, s_stereo, s_out);
    prv_assert_lane(1, 80);
  }
}

void test_mic_pair__ignore_unrelated_input_dc_and_clipping(void) {
  for (unsigned variant = 0; variant < 5; ++variant) {
    MicPair state = {};
    prv_voice(1);
    for (unsigned i = 0; i < MIC_PAIR_FRAMES; ++i) {
      if (variant == 0) {
        s_stereo[2 * i] = 0;
        s_stereo[2 * i + 1] = INT16_MAX;
      }
      if (variant == 1) {
        s_stereo[2 * i] = INT16_MAX;
        s_stereo[2 * i + 1] = (i % 2 == 0) ? -700 : 700;
      }
      if (variant == 2)
        s_stereo[2 * i + 1] = (i % 2 == 0) ? INT16_MIN : INT16_MAX;
      if (variant == 3)
        s_stereo[2 * i] = (i % 4 == 0) ? -30 : 10;
      if (variant == 4)
        s_stereo[2 * i + 1] = (i % 2 == 0) ? -700 : 700;
    }
    for (int i = 0; i < 30; ++i) {
      mic_pair_select(&state, s_stereo, s_out);
      prv_assert_lane(0, 0);
    }
  }
}

void test_mic_pair__lost_secondary_returns_to_primary(void) {
  MicPair state = {.channel = 1};
  prv_voice(0);
  for (unsigned i = 0; i < MIC_PAIR_FRAMES; ++i)
    s_stereo[2 * i + 1] = INT16_MIN;
  mic_pair_select(&state, s_stereo, s_out);
  cl_assert_equal_i(PairReasonLost, state.reason);
  prv_assert_lane(0, 80);
  mic_pair_select(&state, s_stereo, s_out);
  prv_assert_lane(0, 0);
}

// Quiet 500 Hz input. The other port also carries a 1 kHz harmonic.
static void prv_quiet_voice(void) {
  for (unsigned i = 0; i < MIC_PAIR_FRAMES; ++i) {
    s_stereo[2 * i] = prv_sine(2 * i) / 8;
    s_stereo[2 * i + 1] = prv_sine(2 * i) / 3 + prv_sine(4 * i) / 10;
  }
}

void test_mic_pair__quiet_muffled_input_needs_three_matches(void) {
  MicPair state = {};
  prv_quiet_voice();
  for (int i = 0; i < 2; ++i) {
    mic_pair_select(&state, s_stereo, s_out);
    cl_assert_equal_i(PairReasonPending, state.reason);
    prv_assert_lane(0, 0);
  }
  mic_pair_select(&state, s_stereo, s_out);
  cl_assert_equal_i(PairReasonQuiet, state.reason);
  prv_assert_lane(1, 80);
}

void test_mic_pair__loud_spare_delays_quiet_recovery(void) {
  MicPair state = {};
  prv_quiet_voice();
  for (unsigned i = 0; i < MIC_PAIR_FRAMES; ++i) {
    s_stereo[2 * i + 1] = 8 * prv_sine(2 * i);
  }
  mic_pair_select(&state, s_stereo, s_out);
  prv_quiet_voice();
  for (int i = 0; i < 9; ++i) {
    mic_pair_select(&state, s_stereo, s_out);
    prv_assert_lane(0, 0);
  }
  mic_pair_select(&state, s_stereo, s_out);
  prv_assert_lane(1, 80);
}

void test_mic_pair__quiet_gain_alone_keeps_primary(void) {
  MicPair state = {};
  prv_quiet_voice();
  for (unsigned i = 0; i < MIC_PAIR_FRAMES; ++i) {
    s_stereo[2 * i + 1] = 3 * s_stereo[2 * i];
  }
  for (int i = 0; i < 20; ++i) {
    mic_pair_select(&state, s_stereo, s_out);
    prv_assert_lane(0, 0);
  }
}

static void prv_contact_frame(bool scratch, bool both) {
  uint32_t noise = 137;
  for (unsigned i = 0; i < MIC_PAIR_FRAMES; ++i) {
    noise = noise * 1664525U + 1013904223U;
    const int16_t rub = scratch ? (int)(noise >> 23) - 256 : 0;
    s_stereo[2 * i] = prv_sine(i) + rub;
    s_stereo[2 * i + 1] = prv_sine(i) + (both ? rub : 0);
  }
}

void test_mic_pair__scrape_after_shared_speech_fades_and_recovers(void) {
  MicPair state = {};
  prv_contact_frame(false, false);
  mic_pair_select(&state, s_stereo, s_out);
  prv_contact_frame(true, false);
  for (unsigned i = 0; i < 3; i++) {
    mic_pair_select(&state, s_stereo, s_out);
    cl_assert_equal_i(PairReasonProtect, state.reason);
    prv_assert_lane(0, 0);
  }
  mic_pair_select(&state, s_stereo, s_out);
  cl_assert_equal_i(PairReasonContact, state.reason);
  cl_assert_equal_i(s_stereo[0], s_out[0]);
  prv_assert_lane(1, 80);
  for (unsigned i = 0; i < 100; i++) {
    mic_pair_select(&state, s_stereo, s_out);
    cl_assert_equal_i(PairReasonBypass, state.reason);
    prv_assert_lane(1, 0);
  }
  prv_contact_frame(false, false);
  for (unsigned i = 0; i < 17; i++) {
    mic_pair_select(&state, s_stereo, s_out);
    cl_assert_equal_i(PairReasonBypass, state.reason);
    cl_assert_equal_i(1, state.channel);
  }
  mic_pair_select(&state, s_stereo, s_out);
  cl_assert_equal_i(PairReasonClear, state.reason);
  cl_assert_equal_i(0, state.channel);
}

void test_mic_pair__contact_requires_recent_agreement_and_one_clear_side(void) {
  for (int variant = 0; variant < 5; variant++) {
    MicPair state = {};
    if (variant != 0) {
      prv_contact_frame(false, false);
      mic_pair_select(&state, s_stereo, s_out);
    }
    if (variant == 1) {
      memset(s_stereo, 0, sizeof(s_stereo));
      for (int i = 0; i < 51; i++)
        mic_pair_select(&state, s_stereo, s_out);
    }
    for (int i = 0; i < 30; i++) {
      prv_contact_frame(variant != 3 || i % 4 != 3, variant == 2);
      if (variant == 4) {
        for (unsigned j = 0; j < MIC_PAIR_FRAMES; j++)
          s_stereo[2 * j + 1] = 0;
      }
      mic_pair_select(&state, s_stereo, s_out);
      cl_assert_equal_i(0, state.channel);
    }
  }
}

void test_mic_pair__avoid_scraping_primary_until_secondary_fails(void) {
  MicPair state = {.channel = 1};
  prv_contact_frame(true, false);
  for (unsigned i = 0; i < 30; i++) {
    mic_pair_select(&state, s_stereo, s_out);
    prv_assert_lane(1, 0);
  }
  for (unsigned i = 0; i < MIC_PAIR_FRAMES; i++) {
    s_stereo[2 * i + 1] = 0;
  }
  mic_pair_select(&state, s_stereo, s_out);
  prv_assert_lane(0, 80);
}
