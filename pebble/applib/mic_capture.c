/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <applib/applib_malloc.auto.h>
#include <applib/mic_capture_private.h>
#include <kernel/events.h>
#include <kernel/pebble_tasks.h>
#include <pebble/services/mic_capture.h>
#include <pebble/services/mic_manager.h>
#include <process_state/app_state/app_state.h>
#include <syscall/syscall.h>

// Reserved opaque context for paired capture on this fork. Never dereferenced.
// On stock firmware the same request continues to produce ordinary mono.
#define PAIR_CONTEXT ((void *)(uintptr_t)0x50414952U)

#define DIAGNOSTIC_CONTEXT ((void *)(uintptr_t)0x50414953U)

static bool prv_paired(void *context) {
  return context == PAIR_CONTEXT || context == DIAGNOSTIC_CONTEXT;
}

static MicCaptureState *prv_state(void) {
  return pebble_task_get_current() == PebbleTask_App ? app_state_get_mic_capture_state() : nullptr;
}

static void prv_teardown(MicCaptureState *state) {
  event_service_client_unsubscribe(&state->event_info);
  state->session = 0;
  state->handlers = (MicCaptureHandlers){};
  state->context = nullptr;
}

static void prv_event(PebbleEvent *event, void *context) {
  MicCaptureState *state = context;
  if (!state->session || state->session != event->mic_capture.session) {
    return;
  }
  if (event->mic_capture.type == MicCaptureEventData) {
    const size_t count = prv_paired(state->context)
                             ? sys_mic_capture_read_pair(state->session, state->frame)
                             : sys_mic_capture_read(state->session, state->frame);
    if (count == MIC_MANAGER_PAIR_WORDS && state->context == PAIR_CONTEXT) {
      // Legacy subscribers expect exactly zero or one in the final word.
      state->frame[count - 1] &= 1;
    }
    if (count) {
      state->handlers.data(state->frame, count, state->context);
    }
    return;
  }
  const MicCaptureStoppedHandler stopped = state->handlers.stopped;
  void *ctx = state->context;
  prv_teardown(state);
  stopped((MicCaptureStopReason)event->mic_capture.stop_reason, ctx);
}

MicCaptureStartResult mic_capture_start(MicCaptureHandlers handlers, void *context) {
  MicCaptureState *state = prv_state();
  if (!state)
    return MicCaptureStartErrNotForeground;
  if (!handlers.data || !handlers.stopped)
    return MicCaptureStartErrInvalidArgs;
  if (state->session)
    return MicCaptureStartErrBusy;
  // Kept until the app exits, so a data handler that stops capture can still read its samples
  if (!state->frame) {
#ifdef CONFIG_SERVICE_MIC_MANAGER_PAIR
    const unsigned words = MIC_MANAGER_PAIR_WORDS;
#else
    const unsigned words = MIC_CAPTURE_FRAME_SAMPLES;
#endif
    state->frame = applib_malloc(words * sizeof(*state->frame));
  }
  if (!state->frame)
    return MicCaptureStartErrNoMemory;
  state->handlers = handlers;
  state->context = context;
  // Subscribe before starting hardware so the first frame cannot be lost.
  event_service_client_subscribe(&state->event_info);
  const int32_t result = sys_mic_capture_start(prv_paired(context));
  if (result <= 0) {
    prv_teardown(state);
    return (MicCaptureStartResult)-result;
  }
  state->session = (uint32_t)result;
  return MicCaptureStartOk;
}

void mic_capture_stop(void) {
  MicCaptureState *state = prv_state();
  if (!state || !state->session)
    return;
  sys_mic_capture_stop(state->session);
  prv_teardown(state);
}

bool mic_capture_is_active(void) {
  MicCaptureState *state = prv_state();
  return state && state->session && sys_mic_capture_is_active(state->session);
}

void mic_capture_state_init(MicCaptureState *state) {
  *state = (MicCaptureState){
    .event_info = {.type = PEBBLE_MIC_CAPTURE_EVENT, .handler = prv_event, .context = state},
  };
}
