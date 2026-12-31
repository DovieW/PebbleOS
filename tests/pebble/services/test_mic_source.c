/* SPDX-FileCopyrightText: 2026 Dovie Weinstock */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <pbl/drivers/audio.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/scratch.h>
#include <pbl/kernel/work.h>

#include <clar.h>
#include <fake_mutex.h>
#include <services/mic_manager/mic_source.h>
#include <stubs_logging.h>

#define PERIOD    320U
#define MAX_CALLS 40U

const struct pbl_audio *const MIC = nullptr;

static struct pbl_audio_stream s_stream;
static pbl_work_call_fn_t s_work;
static int16_t s_buffer[MIC_MANAGER_PAIR_WORDS];
static int16_t s_first[MAX_CALLS], s_last[MAX_CALLS];
static unsigned s_calls, s_starts, s_periods, s_allocations;
static bool s_reject_work, s_reject_stereo, s_fail_ring, s_fail_fifo, s_locked;
static size_t s_space;

void pbl_irq_lock(void) {
  cl_assert(!s_locked);
  s_locked = true;
}

void pbl_irq_unlock(void) {
  cl_assert(s_locked);
  s_locked = false;
}

void pbl_scratch_get_stats(struct pbl_scratch_stats *stats) {
  *stats = (struct pbl_scratch_stats){.max_free = s_space};
}

void *pbl_scratch_malloc(size_t size) {
  cl_assert(size <= s_space);
  if (size > 10240 && s_fail_fifo) {
    return nullptr;
  }
  ++s_allocations;
  return malloc(size);
}

void pbl_scratch_free(void *ptr) {
  if (ptr) {
    --s_allocations;
    free(ptr);
  }
}

size_t pbl_audio_ring_bytes(const struct pbl_audio_stream *stream) {
  return stream->periods * stream->period_frames * stream->channels * sizeof(int16_t);
}

void *pbl_audio_buf_alloc(size_t size) {
  if (size > 1280 && s_fail_ring) {
    return nullptr;
  }
  ++s_allocations;
  return malloc(size);
}

void pbl_audio_buf_free(void *ptr) {
  pbl_scratch_free(ptr);
}

int pbl_audio_start(const struct pbl_audio *audio, enum pbl_audio_dir dir,
                    const struct pbl_audio_stream *stream) {
  cl_assert_equal_i(PBL_AUDIO_CAPTURE, dir);
  cl_assert_equal_i(16000, stream->rate);
  cl_assert_equal_i(PERIOD, stream->period_frames);
  cl_assert_equal_i(2, stream->periods);
  cl_assert_equal_i(2, s_allocations);
  ++s_starts;
  if (stream->channels == 2 && s_reject_stereo) {
    return -ENOTSUP;
  }
  s_stream = *stream;
  return 0;
}

int pbl_audio_stop(const struct pbl_audio *audio, enum pbl_audio_dir dir) {
  s_stream = (struct pbl_audio_stream){};
  return 0;
}

int pbl_audio_period_ready(const struct pbl_audio *audio, enum pbl_audio_dir dir, void *period) {
  ++s_periods;
  return 0;
}

bool pbl_sys_work_try_call(pbl_work_call_fn_t cb, void *data) {
  cl_assert(!data);
  if (s_reject_work) {
    return false;
  }
  cl_assert(!s_work);
  s_work = cb;
  return true;
}

static void prv_dispatch(void) {
  cl_assert(s_work);
  pbl_work_call_fn_t run = s_work;
  s_work = nullptr;
  run(nullptr);
}

static void prv_data(int16_t *samples, size_t count, void *context) {
  cl_assert(!s_locked);
  cl_assert(samples == s_buffer);
  cl_assert_equal_i((uintptr_t)context, count);
  cl_assert(s_calls < MAX_CALLS);
  s_first[s_calls] = samples[0];
  s_last[s_calls++] = samples[count - 1];
}

static bool prv_start(MicClient client, size_t count) {
  return mic_source_start(client, prv_data, (void *)(uintptr_t)count, s_buffer, count);
}

// Pass a distinct value on each channel and overwrite the DMA period immediately.
static void prv_period(int value) {
  int16_t *buf = s_stream.buf;
  for (unsigned i = 0; i < PERIOD; ++i) {
    buf[i * s_stream.channels] = value;
    if (s_stream.channels == 2) {
      buf[2 * i + 1] = -value;
    }
  }
  s_stream.period_done(nullptr, PBL_AUDIO_CAPTURE, buf, nullptr, nullptr);
  memset(buf, 0, PERIOD * s_stream.channels * sizeof(int16_t));
}

void test_mic_source__initialize(void) {
  s_space = 65536;
  s_calls = s_starts = s_periods = 0;
  s_reject_work = s_reject_stereo = s_fail_ring = s_fail_fifo = false;
}

void test_mic_source__cleanup(void) {
  mic_source_stop();
  cl_assert(!s_locked);
  cl_assert(!s_work);
  cl_assert_equal_i(0, s_allocations);
  fake_mutex_reset(true);
}

void test_mic_source__queue_overflow_keeps_latest_sixteen_whole_periods(void) {
  cl_assert(prv_start(MicClientAppCapture, PERIOD));
  cl_assert_equal_i(2, s_stream.channels);
  cl_assert(!prv_start(MicClientAppStream, PERIOD));
  for (int i = 0; i < 22; ++i) {
    prv_period(i);
  }
  cl_assert_equal_i(22, s_periods);
  cl_assert_equal_i(0, s_calls);
  prv_dispatch();
  cl_assert_equal_i(8, s_calls);
  prv_dispatch();
  cl_assert_equal_i(16, s_calls);
  for (unsigned i = 0; i < s_calls; ++i) {
    cl_assert_equal_i(i + 6, s_first[i]);
    cl_assert_equal_i(i + 6, s_last[i]);
  }
}

void test_mic_source__selection_restarts_on_the_first_input(void) {
  for (unsigned pass = 0; pass < 2; ++pass) {
    cl_assert(prv_start(MicClientAppCapture, PERIOD));
    cl_assert_equal_i(2, s_stream.channels);
    // Two related tones. Only the second input also has the 1 kHz harmonic.
    int16_t *buf = s_stream.buf;
    for (int i = 0; i < PERIOD; ++i) {
      const int low = abs(i % 64 - 32) - 16;
      const int mid = abs(i % 16 - 8) - 4;
      buf[2 * i] = low;
      buf[2 * i + 1] = 4 * low + 12 * mid;
    }
    for (int n = 0; n < 4; ++n) {
      s_stream.period_done(nullptr, PBL_AUDIO_CAPTURE, buf, nullptr, nullptr);
      prv_dispatch();
      cl_assert_equal_i(buf[2 * PERIOD - 2 + (n >= 2)], s_last[s_calls - 1]);
    }
    mic_source_stop();
  }
}

void test_mic_source__mono_on_low_heap_ring_fifo_or_driver_failure(void) {
  for (int i = 0; i < 4; ++i) {
    s_starts = 0;
    s_space = i == 0 ? 26000 : 65536;
    s_fail_ring = i == 1;
    s_fail_fifo = i == 2;
    s_reject_stereo = i == 3;
    cl_assert(prv_start(MicClientAppCapture, PERIOD));
    cl_assert_equal_i(1, s_stream.channels);
    cl_assert_equal_i(i == 3 ? 2 : 1, s_starts);
    prv_period(42);
    prv_dispatch();
    cl_assert_equal_i(42, s_last[i]);
    mic_source_stop();
    cl_assert_equal_i(0, s_allocations);
  }
  s_space = 4100;
  cl_assert(!prv_start(MicClientAppCapture, PERIOD));
  cl_assert_equal_i(0, s_allocations);
}

void test_mic_source__dictation_stream_and_other_frame_sizes_stay_mono(void) {
  const MicClient clients[] = {MicClientVoiceDictation, MicClientAppStream, MicClientAppCapture};
  for (int i = 0; i < 3; ++i) {
    cl_assert(prv_start(clients[i], i == 2 ? 2 * PERIOD : PERIOD));
    cl_assert_equal_i(1, s_stream.channels);
    prv_period(10);
    if (i == 2) {
      cl_assert(!s_work);
      prv_period(20);
    }
    prv_dispatch();
    cl_assert_equal_i(10, s_first[i]);
    cl_assert_equal_i(i == 2 ? 20 : 10, s_last[i]);
    mic_source_stop();
  }
}

void test_mic_source__retry_dispatch_and_stop_before_work_runs(void) {
  cl_assert(prv_start(MicClientAppCapture, PERIOD));
  s_reject_work = true;
  prv_period(1);
  cl_assert(!s_work);
  s_reject_work = false;
  prv_period(2);
  prv_dispatch();
  cl_assert_equal_i(2, s_calls);
  prv_period(3);
  mic_source_stop();
  prv_dispatch();
  cl_assert_equal_i(2, s_calls);
  cl_assert(prv_start(MicClientVoiceDictation, PERIOD));
  prv_period(4);
  prv_dispatch();
  cl_assert_equal_i(4, s_first[2]);
}

void test_mic_source__pending_work_survives_change_of_frame_size(void) {
  cl_assert(prv_start(MicClientAppCapture, PERIOD));
  prv_period(1);
  cl_assert(s_work);
  mic_source_stop();
  cl_assert(prv_start(MicClientVoiceDictation, PERIOD));
  prv_period(2);
  prv_dispatch();
  cl_assert_equal_i(1, s_calls);
  cl_assert_equal_i(2, s_first[0]);
  cl_assert_equal_i(2, s_last[0]);
}

void test_mic_source__paired_period_contains_both_lanes_and_selector(void) {
  s_reject_stereo = true;
  cl_assert(!prv_start(MicClientAppCapture, MIC_MANAGER_PAIR_WORDS));
  s_reject_stereo = false;
  cl_assert(prv_start(MicClientAppCapture, MIC_MANAGER_PAIR_WORDS));
  cl_assert_equal_i(2, s_stream.channels);
  prv_period(77);
  prv_dispatch();
  for (unsigned i = 0; i < PERIOD; ++i) {
    cl_assert_equal_i(77, s_buffer[2 * i]);
    cl_assert_equal_i(-77, s_buffer[2 * i + 1]);
  }
  cl_assert_equal_i(2, s_last[0]); // No advantage, first input.
}
