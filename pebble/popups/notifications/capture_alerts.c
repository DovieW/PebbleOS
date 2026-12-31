/* SPDX-FileCopyrightText: 2026 Dovie Weinstock */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_SERVICE_MIC_CAPTURE
#include "capture_alerts.h"

#include <string.h>

#include <pebble/services/evented_timer.h>
#include <pebble/services/mic_capture.h>
#include <process_management/app_manager.h>

// Bound memory even for long recordings. Older alerts stay in history.
static NotificationInfo s_pending[32];
static unsigned s_count;
static unsigned s_grace;
static AppInstallId s_owner;
static CaptureAlertPresent s_present;
static EventedTimerID s_timer;

static void prv_drop(unsigned i) {
  --s_count;
  memmove(&s_pending[i], &s_pending[i + 1], (s_count - i) * sizeof(*s_pending));
}

void capture_alerts_remove(const Uuid *id, NotificationType type) {
  for (unsigned i = 0; i < s_count; ++i) {
    if (s_pending[i].type == type && uuid_equal(id, &s_pending[i].id)) {
      prv_drop(i);
      return;
    }
  }
}

static bool prv_recording(void) {
  if (!mic_capture_service_recording())
    return false;
  s_owner = app_manager_get_current_app_id();
  // Let the app finish uploading and show its short receipt.
  s_grace = 8;
  return true;
}

static void prv_tick(void *unused);

static void prv_schedule(void) {
  if (!s_count || s_timer)
    return;
  s_timer = evented_timer_register(1000, false, prv_tick, nullptr);
  if (!s_timer)
    s_count = 0;
}

static void prv_tick(void *unused) {
  s_timer = EVENTED_TIMER_INVALID_ID;
  if (!s_count)
    return;
  if (!prv_recording()) {
    if (s_grace && app_manager_get_current_app_id() == s_owner) {
      --s_grace;
    } else {
      s_grace = 0;
      NotificationInfo next = s_pending[0];
      prv_drop(0);
      s_present(&next.id, next.type);
    }
  }
  prv_schedule();
}

bool capture_alerts_defer(const Uuid *id, NotificationType type, CaptureAlertPresent present) {
  if (!prv_recording() && !s_count)
    return false;
  capture_alerts_remove(id, type);
  if (s_count == sizeof(s_pending) / sizeof(*s_pending))
    prv_drop(0);
  s_pending[s_count++] = (NotificationInfo){.type = type, .id = *id};
  s_present = present;
  prv_schedule();
  return true;
}
#endif
