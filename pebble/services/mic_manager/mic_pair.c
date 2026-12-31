/* SPDX-FileCopyrightText: 2026 Dovie Weinstock */
/* SPDX-License-Identifier: Apache-2.0 */

#include "mic_pair.h"

#include <stdbool.h>
#include <stdlib.h>

#define CONTACT_FRAMES 4U
#define GROUPS         (MIC_PAIR_FRAMES / 8)
#define FADE_SAMPLES   80U

typedef struct {
  uint32_t level;
  uint32_t mid;
  uint32_t high;
  uint32_t clipped;
} Levels;

// The second difference of four-sample sums emphasizes the middle of the
// speech band. Compare it to total AC (rumble) and first differences (hiss).
static Levels prv_measure(const int16_t *lane) {
  int32_t sum = 0;
  for (unsigned i = 0; i < MIC_PAIR_FRAMES; ++i) {
    sum += lane[2 * i];
  }
  const int32_t mean = sum / (int32_t)MIC_PAIR_FRAMES;
  Levels levels = {};
  int32_t prev = 0, older = 0;
  for (unsigned i = 0; i < MIC_PAIR_FRAMES; i += 4) {
    int32_t block = 0;
    for (unsigned j = i; j < i + 4; ++j) {
      const int32_t x = lane[2 * j];
      block += x;
      levels.level += abs(x - mean);
      levels.clipped += abs(x) > 32400;
      if (j) {
        levels.high += abs(x - lane[2 * j - 2]);
      }
    }
    if (i >= 8) {
      levels.mid += abs(block - 2 * prev + older);
    }
    older = prev;
    prev = block;
  }
  return levels;
}

static MicPairReason prv_candidate(Levels current, Levels other, bool allow_quiet) {
  if (other.clipped > 2 || other.mid < 4 * MIC_PAIR_FRAMES || other.level < 2 * MIC_PAIR_FRAMES) {
    return PairReasonNoAdvantage;
  }
  if (current.clipped > 4 && other.mid > 12 * MIC_PAIR_FRAMES) {
    return PairReasonClipping;
  }
  if (other.high * 5 > other.mid * 2 || other.mid * 2 < other.level) {
    return PairReasonNoAdvantage;
  }
  // A partially covered port can leave too little contrast for the usual
  // test. In quiet passages, allow a smaller change in spectral balance
  // (10% instead of 20%) only within a narrow range of relative levels.
  if (allow_quiet && !other.clipped && current.mid < 10 * MIC_PAIR_FRAMES &&
      other.level > 2 * current.level && other.level < 4 * current.level &&
      other.level > 2 * MIC_PAIR_FRAMES && other.mid > 4 * MIC_PAIR_FRAMES &&
      other.mid > 3 * current.mid &&
      10ULL * current.level * other.mid > 11ULL * other.level * current.mid) {
    return PairReasonQuiet;
  }
  const bool muffled = current.mid < 12 * MIC_PAIR_FRAMES && other.level > 2 * current.level &&
                       other.mid > 4 * current.mid && other.level < 4096 * MIC_PAIR_FRAMES &&
                       5ULL * current.level * other.mid > 6ULL * other.level * current.mid;
  const bool rumble = current.level > 4 * other.level && current.level > 5 * current.mid &&
                      4 * other.mid >= current.mid;
  if (muffled) {
    return PairReasonMuffled;
  }
  return rumble ? PairReasonRumble : PairReasonNoAdvantage;
}

// A competing voice or rustle can be much louder on the other side.
// Check positive correlation at 2 kHz across +/-1 ms before switching.
static bool prv_related(const int16_t *stereo) {
  int16_t blocks[2][GROUPS];
  for (unsigned lane = 0; lane < 2; ++lane) {
    int32_t total = 0;
    for (unsigned i = 0; i < GROUPS; ++i) {
      int32_t sum = 0;
      for (unsigned j = 0; j < 8; ++j) {
        sum += stereo[2 * (8 * i + j) + lane];
      }
      blocks[lane][i] = sum / 8;
      total += blocks[lane][i];
    }
    for (unsigned i = 0; i < GROUPS; ++i) {
      blocks[lane][i] = (blocks[lane][i] - total / (int32_t)GROUPS) / 2;
    }
  }

  for (int lag = -2; lag <= 2; ++lag) {
    int64_t xy = 0, xx = 0, yy = 0;
    for (int i = 2; i < (int)GROUPS - 2; ++i) {
      const int32_t a = blocks[0][i], b = blocks[1][i + lag];
      xy += a * b;
      xx += a * a;
      yy += b * b;
    }
    if (xx < GROUPS - 4 || yy < GROUPS - 4 || xy <= 0) {
      continue;
    }
    // Keep the squared comparison below 2^61, even on clipped input.
    while (xx > (1 << 27) || yy > (1 << 27)) {
      xx >>= 1;
      yy >>= 1;
      xy >>= 1;
    }
    if (25 * xy * xy > 12 * xx * yy) {
      return true;
    }
  }
  return false;
}

// A scrape can mask the shared voice entirely. Establish agreement before
// the burst, then look for sustained, one-sided broadband interference.
static bool prv_rough(Levels a, Levels b) {
  return a.level > 8 * MIC_PAIR_FRAMES && a.level > 2 * b.level && a.high * 5 > a.level * 2 &&
         a.high > 4 * b.high && 2ULL * a.high * b.level > 3ULL * b.high * a.level;
}

static bool prv_contact(MicPair *state, const int16_t *stereo, Levels current, Levels other) {
  if (current.level > 3 * MIC_PAIR_FRAMES && other.level > 3 * MIC_PAIR_FRAMES &&
      current.level < 2 * other.level && other.level < 2 * current.level && prv_related(stereo)) {
    state->shared = 50; // Trust this pair for one second.
  } else if (state->shared) {
    --state->shared;
  }
  if (state->shared && !other.clipped && other.level >= 2 * MIC_PAIR_FRAMES &&
      prv_rough(current, other)) {
    if (++state->contact >= CONTACT_FRAMES) { // Four consecutive periods (80 ms).
      return true;
    }
  } else {
    state->contact = 0;
  }
  return false;
}

static MicPairReason prv_decision(MicPair *state, const int16_t *stereo) {
  const Levels current = prv_measure(stereo + state->channel);
  const Levels other = prv_measure(stereo + (1 - state->channel));
  if (state->bypass) {
    // Do not bounce back between short gaps in the same scrape.
    if (!current.level || (current.clipped > 4 && !other.clipped)) {
      return current.level ? PairReasonClipping : PairReasonLost;
    }
    if (prv_rough(other, current)) {
      state->clear = 0;
    } else if (++state->clear >= 18) { // 360 ms without interference.
      return PairReasonClear;
    }
    return PairReasonBypass;
  }
  if (prv_contact(state, stereo, current, other)) {
    return PairReasonContact;
  }
  if (!state->channel) {
    // Do not follow a competing voice through a short dip in its level.
    // Only the extra quiet-input test waits for this 160 ms window.
    if (other.level > 75 * MIC_PAIR_FRAMES || current.mid > 12 * MIC_PAIR_FRAMES) {
      state->quiet_delay = 8;
    } else if (state->quiet_delay) {
      --state->quiet_delay;
    }
    // A stuck input has no variation to correlate. Wait 100 ms before
    // trusting the other port, and reject a flat or saturated spare.
    if (current.level) {
      state->flat = 0;
    } else if (state->flat < 5) {
      ++state->flat;
    }
    if (state->flat == 5 && other.level >= 2 * MIC_PAIR_FRAMES && other.clipped <= 2 &&
        other.mid >= 4 * MIC_PAIR_FRAMES && 5 * other.high <= 2 * other.mid) {
      return PairReasonFlat;
    }
    // Keep a clear primary input through brief pauses and consonants.
    if (current.mid > 10 * MIC_PAIR_FRAMES && 3 * current.mid > other.mid &&
        current.level < 3 * current.mid) {
      state->protect = 16;
      state->window = 0;
    }
    if (state->protect) {
      --state->protect;
      return PairReasonProtect;
    }
  } else {
    if (!current.level || (current.clipped > 4 && !other.clipped)) {
      return current.level ? PairReasonClipping : PairReasonLost;
    }
    if (prv_rough(other, current)) {
      state->recovery = 0;
      return PairReasonRoughSpare;
    }
    // Return to the normal input promptly once it recovers.
    if (other.mid > 9 * MIC_PAIR_FRAMES && 2 * other.mid > current.mid &&
        2 * other.mid > other.level) {
      state->recovery += 2;
      if (state->recovery >= 3) {
        return PairReasonRecovered;
      }
    } else if (state->recovery) {
      --state->recovery;
    }
  }

  const bool allow_quiet = !state->channel && !state->quiet_delay;
  MicPairReason reason = PairReasonRoughSpare;
  if (!prv_rough(other, current)) {
    reason = prv_candidate(current, other, allow_quiet);
    if (reason >= PairReasonContact && !prv_related(stereo)) {
      reason = PairReasonUnrelated;
    }
  }
  if (reason >= PairReasonContact) {
    if (!state->window) {
      state->matches = 0;
    }
    if (++state->matches >= 3 || (current.clipped > 4 && !other.clipped)) {
      return current.clipped > 4 && !other.clipped ? PairReasonClipping : reason;
    }
    state->window = 16;
    return PairReasonPending;
  }
  if (state->window) {
    --state->window;
  }
  return state->contact ? PairReasonPending : reason;
}

void mic_pair_select(MicPair *state, const int16_t *stereo, int16_t *mono) {
  const unsigned before = state->channel;
  unsigned i = 0;
  const MicPairReason reason = prv_decision(state, stereo);
  if (reason >= PairReasonContact) {
    *state =
        (MicPair){.channel = 1U - before, .bypass = state->contact >= CONTACT_FRAMES && !before};
    for (; i < FADE_SAMPLES; ++i) {
      const int32_t old = stereo[2 * i + before];
      const int32_t next = stereo[2 * i + state->channel];
      mono[i] = (old * (int32_t)(FADE_SAMPLES - i) + next * (int32_t)i) / (int32_t)FADE_SAMPLES;
    }
  }
  state->reason = reason;
  for (; i < MIC_PAIR_FRAMES; ++i) {
    mono[i] = stereo[2 * i + state->channel];
  }
}
