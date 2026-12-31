/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <pbl/fs/fs.h>
#include <pbl/kernel/malloc.h>

#include <clar.h>
#include <fake_events.h>
#include <fake_mutex.h>
#include <fake_pbl_malloc.h>
#include <fake_settings.h>
#include <kernel/events.h>
#include <kernel/ui/modals/modal_manager.h>
#include <pebble/services/blob_db/app_db.h>
#include <pebble/services/evented_timer.h>
#include <pebble/services/mic_capture.h>
#include <pebble/services/mic_manager.h>
#include <popups/notifications/capture_alerts.h>
#include <process_management/app_install_manager_private.h>
#include <process_management/app_manager.h>
#include <process_management/pebble_process_md.h>
#include <services/mic_manager/mic_source.h>
#include <stubs_logging.h>

static const Uuid s_app = {.byte0 = 1};
static const Uuid s_other = {.byte0 = 2};
static PebbleProcessMd s_md;
static bool s_have_md;
static bool s_watchface;
static bool s_modal;
static bool s_running;
static bool s_driver_fails;
static unsigned s_starts;
static MicDataHandlerCB s_handler;
static void *s_context;
static int16_t *s_buffer;
static size_t s_buffer_len;
static unsigned int s_largest_free;

void pbl_heap_stats(struct pbl_heap *heap, unsigned int *used, unsigned int *free_bytes,
                    unsigned int *max_free) {
  cl_assert(heap == pbl_malloc_heap());
  *used = 0;
  *free_bytes = *max_free = s_largest_free;
}

const PebbleProcessMd *app_manager_get_current_app_md(void) {
  return s_have_md ? &s_md : nullptr;
}

bool app_manager_is_watchface_running(void) {
  return s_watchface;
}
bool modal_manager_get_enabled(void) {
  return true;
}
ModalProperty modal_manager_get_properties(void) {
  return s_modal ? ModalProperty_Exists : ModalPropertyDefault;
}

int pbl_fs_unlink(const char *path) {
  fake_settings_reset();
  return 0;
}

bool mic_source_start(MicClient client, MicDataHandlerCB handler, void *context, int16_t *buffer,
                      size_t len) {
  cl_assert(client == MicClientAppCapture || client == MicClientVoiceDictation);
  if (s_running || s_driver_fails)
    return false;
  s_running = true;
  s_starts++;
  s_handler = handler;
  s_context = context;
  s_buffer = buffer;
  s_buffer_len = len;
  return true;
}

void mic_source_stop(void) {
  s_running = false;
  s_handler = nullptr;
}

static void prv_deliver(int16_t value) {
  cl_assert(s_running);
  for (size_t i = 0; i < s_buffer_len; i++)
    s_buffer[i] = value;
  s_handler(s_buffer, s_buffer_len, s_context);
}

static unsigned s_install_callbacks;
void app_install_clear_app_db(void) {
}
bool app_fetch_in_progress(void) {
  return false;
}
void app_fetch_cancel_from_sys_work(void) {
}
bool app_install_do_callbacks(InstallEventType type, AppInstallId id, Uuid *uuid,
                              InstallCallbackDoneCallback cb, void *data) {
  s_install_callbacks++;
  pbl_free(uuid);
  return true;
}

static void prv_snapshot(const Uuid *first, const Uuid *second) {
  const Uuid *apps[] = {&s_app, &s_other};
  for (unsigned i = 0; i < 2; i++) {
    AppDBEntry entry = {.uuid = *apps[i]};
    if ((first && uuid_equal(first, apps[i])) || (second && uuid_equal(second, apps[i]))) {
      entry.permissions = APP_DB_PERMISSION_MICROPHONE;
    }
    cl_assert_equal_i(
        0, app_db_insert((uint8_t *)apps[i], UUID_SIZE, (uint8_t *)&entry, sizeof(entry)));
  }
}

static uint32_t prv_start(void) {
  prv_snapshot(&s_app, nullptr);
  const int32_t session = mic_capture_service_start(PebbleTask_App);
  cl_assert(session > 0);
  cl_assert(s_running);
  cl_assert_equal_i(320, s_buffer_len);
  // The driver writes into kernel heap that only lives as long as the capture
  cl_assert(fake_pbl_malloc_contains(s_buffer));
  return (uint32_t)session;
}

static void prv_stopped(uint32_t session, MicCaptureStopReason reason) {
  cl_assert(!s_running);
  PebbleEvent event = fake_event_get_last();
  cl_assert_equal_i(PEBBLE_MIC_CAPTURE_EVENT, event.type);
  cl_assert_equal_i(MicCaptureEventStopped, event.mic_capture.type);
  cl_assert_equal_i(reason, event.mic_capture.stop_reason);
  cl_assert_equal_i(session, event.mic_capture.session);
  int16_t samples[320];
  cl_assert_equal_i(0, mic_capture_service_read(PebbleTask_App, session, samples));
}

void test_mic_capture__initialize(void) {
  fake_event_init();
  fake_mutex_reset(false);
  fake_settings_reset();
  fake_pbl_malloc_clear_tracking();
  s_largest_free = 32768;
  s_md = (PebbleProcessMd){.uuid = s_app, .is_unprivileged = true};
  s_have_md = true;
  s_watchface = false;
  s_modal = false;
  s_running = false;
  s_driver_fails = false;
  s_starts = 0;
  app_db_init();
  s_install_callbacks = 0;
  mic_manager_init();
  mic_capture_service_init();
}

void test_mic_capture__cleanup(void) {
  mic_capture_service_stop_for_task(PebbleTask_App);
  mic_manager_release(MicClientVoiceDictation);
  fake_settings_reset();
  fake_mutex_assert_all_unlocked();
  fake_pbl_malloc_check_net_allocs();
}

void test_mic_capture__permission_required_and_grants_are_app_specific(void) {
  cl_assert_equal_i(-MicCaptureStartErrPermissionDenied, mic_capture_service_start(PebbleTask_App));
  prv_snapshot(&s_other, nullptr);
  cl_assert_equal_i(-MicCaptureStartErrPermissionDenied, mic_capture_service_start(PebbleTask_App));
  cl_assert_equal_i(0, s_starts);
  const uint32_t session = prv_start();
  mic_capture_service_stop(PebbleTask_App, session);
  app_db_init();
  cl_assert(app_db_microphone_granted(&s_app));
  cl_assert(mic_capture_service_start(PebbleTask_App) > 0);
}

void test_mic_capture__raw_pcm_queue_is_bounded_and_preserves_signed_samples(void) {
  s_largest_free = 16384;
  const uint32_t session = prv_start();
  prv_deliver(-1234);
  prv_deliver(2345);
  prv_deliver(32767);
  cl_assert_equal_i(1, fake_event_get_count());
  int16_t samples[320];
  cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, session, samples));
  for (int i = 0; i < 320; i++)
    cl_assert_equal_i(-1234, samples[i]);
  cl_assert_equal_i(2, fake_event_get_count());
  cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, session, samples));
  cl_assert_equal_i(2345, samples[319]);
  cl_assert_equal_i(0, mic_capture_service_read(PebbleTask_App, session, samples));
  prv_deliver(-42);
  cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, session, samples));
  cl_assert_equal_i(-42, samples[0]);
}

void test_mic_capture__revocation_drops_queued_audio(void) {
  const uint32_t session = prv_start();
  prv_deliver(99);
  prv_snapshot(&s_other, nullptr);
  prv_stopped(session, MicCaptureStopReasonPermissionRevoked);
  cl_assert_equal_i(-MicCaptureStartErrPermissionDenied, mic_capture_service_start(PebbleTask_App));
}

void test_mic_capture__empty_snapshot_and_clear_revoke_capture(void) {
  uint32_t session = prv_start();
  prv_snapshot(nullptr, nullptr);
  prv_stopped(session, MicCaptureStopReasonPermissionRevoked);
  session = prv_start();
  cl_assert_equal_i(0, app_db_flush());
  prv_stopped(session, MicCaptureStopReasonPermissionRevoked);
}

void test_mic_capture__snapshot_update_preserves_a_retained_grant(void) {
  const uint32_t session = prv_start();
  prv_snapshot(&s_other, &s_app);
  cl_assert(mic_capture_service_is_active(PebbleTask_App, session));
  cl_assert_equal_i(0, fake_event_get_count());
}

void test_mic_capture__focus_loss_and_exit_stop_capture(void) {
  const uint32_t session = prv_start();
  mic_capture_service_handle_focus_lost();
  prv_stopped(session, MicCaptureStopReasonFocusLost);
  const uint32_t next = prv_start();
  cl_assert(next != session);
  s_have_md = false;
  const int event_count = fake_event_get_count();
  mic_capture_service_stop_for_task(PebbleTask_App);
  cl_assert(!s_running);
  cl_assert_equal_i(event_count, fake_event_get_count());
}

static void prv_dictation(int16_t *samples, size_t count, void *context) {
}

void test_mic_capture__dictation_preempts_capture(void) {
  const uint32_t session = prv_start();
  int16_t buffer[320];
  cl_assert(mic_manager_acquire(MicClientVoiceDictation, prv_dictation, nullptr, buffer, 320,
                                nullptr, nullptr));
  cl_assert_equal_i(MicClientVoiceDictation, mic_manager_get_owner());
  PebbleEvent event = fake_event_get_last();
  cl_assert_equal_i(session, event.mic_capture.session);
  cl_assert_equal_i(MicCaptureStopReasonInterrupted, event.mic_capture.stop_reason);
  mic_capture_service_stop(PebbleTask_App, session);
  cl_assert(s_running);
  cl_assert_equal_i(-MicCaptureStartErrBusy, mic_capture_service_start(PebbleTask_App));
}

void test_mic_capture__workers_watchfaces_and_obscured_apps_are_refused(void) {
  cl_assert_equal_i(-MicCaptureStartErrNotForeground, mic_capture_service_start(PebbleTask_Worker));
  s_watchface = true;
  cl_assert_equal_i(-MicCaptureStartErrWatchface, mic_capture_service_start(PebbleTask_App));
  s_watchface = false;
  s_modal = true;
  cl_assert_equal_i(-MicCaptureStartErrNotForeground, mic_capture_service_start(PebbleTask_App));
  s_modal = false;
  s_have_md = false;
  cl_assert_equal_i(-MicCaptureStartErrNotForeground, mic_capture_service_start(PebbleTask_App));
  cl_assert_equal_i(0, s_starts);
}

void test_mic_capture__a_stale_session_or_another_app_cannot_read_or_stop(void) {
  const uint32_t old = prv_start();
  mic_capture_service_stop(PebbleTask_App, old);
  const uint32_t session = prv_start();
  prv_deliver(7);
  int16_t samples[320];
  cl_assert_equal_i(0, mic_capture_service_read(PebbleTask_App, old, samples));
  mic_capture_service_stop(PebbleTask_App, old);
  cl_assert(s_running);
  cl_assert_equal_i(0, mic_capture_service_read(PebbleTask_Worker, session, samples));
  s_md.uuid = s_other;
  cl_assert_equal_i(0, mic_capture_service_read(PebbleTask_App, session, samples));
  mic_capture_service_stop(PebbleTask_App, session);
  cl_assert(s_running);
  s_md.uuid = s_app;
  cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, session, samples));
}

static void prv_insert(const Uuid *uuid, uint32_t permissions, size_t len) {
  AppDBEntry entry = {.uuid = *uuid, .permissions = permissions};
  cl_assert_equal_i(0, app_db_insert((uint8_t *)uuid, UUID_SIZE, (uint8_t *)&entry, len));
}

void test_mic_capture__legacy_and_permission_only_metadata_updates(void) {
  uint32_t session = prv_start();
  unsigned callbacks = s_install_callbacks;
  // Granting another app only changes its permissions
  prv_insert(&s_other, APP_DB_PERMISSION_MICROPHONE, sizeof(AppDBEntry));
  cl_assert_equal_i(callbacks, s_install_callbacks);
  cl_assert(mic_capture_service_is_active(PebbleTask_App, session));
  // Revoking another app leaves the capture alone
  prv_insert(&s_other, 0, sizeof(AppDBEntry));
  cl_assert(mic_capture_service_is_active(PebbleTask_App, session));
  cl_assert(!app_db_microphone_granted(&s_other));
  // Identical metadata may be a rebuilt binary, so it reinstalls
  prv_insert(&s_app, APP_DB_PERMISSION_MICROPHONE, sizeof(AppDBEntry));
  cl_assert_equal_i(++callbacks, s_install_callbacks);
  cl_assert(mic_capture_service_is_active(PebbleTask_App, session));
  // Legacy metadata, e.g. from an older companion, reinstalls but leaves the grant alone
  prv_insert(&s_app, 0, APP_DB_LEGACY_ENTRY_SIZE);
  cl_assert_equal_i(++callbacks, s_install_callbacks);
  cl_assert(mic_capture_service_is_active(PebbleTask_App, session));
  cl_assert(app_db_microphone_granted(&s_app));
  // Only the extended form revokes
  prv_insert(&s_app, 0, sizeof(AppDBEntry));
  prv_stopped(session, MicCaptureStopReasonPermissionRevoked);
  cl_assert(!app_db_microphone_granted(&s_app));
}

void test_mic_capture__data_event_is_retried_when_the_queue_is_full(void) {
  const uint32_t session = prv_start();
  fake_event_set_try_put_fails(true);
  prv_deliver(1);
  cl_assert_equal_i(0, fake_event_get_count());
  fake_event_set_try_put_fails(false);
  prv_deliver(2);
  cl_assert_equal_i(1, fake_event_get_count());
  PebbleEvent event = fake_event_get_last();
  cl_assert_equal_i(MicCaptureEventData, event.mic_capture.type);
  cl_assert_equal_i(session, event.mic_capture.session);
  int16_t samples[320];
  cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, session, samples));
  cl_assert_equal_i(1, samples[0]);
}

void test_mic_capture__records_keep_the_legacy_size(void) {
  prv_insert(&s_app, APP_DB_PERMISSION_MICROPHONE, sizeof(AppDBEntry));
  // Older firmware copies the stored length into its smaller AppDBEntry
  cl_assert_equal_i(APP_DB_LEGACY_ENTRY_SIZE, app_db_get_len((uint8_t *)&s_app, UUID_SIZE));
  AppDBEntry entry;
  cl_assert_equal_i(0, app_db_read((uint8_t *)&s_app, UUID_SIZE, (uint8_t *)&entry, sizeof(entry)));
  cl_assert_equal_i(APP_DB_PERMISSION_MICROPHONE, entry.permissions);
  // Deleting the app drops the grant with it
  cl_assert_equal_i(0, app_db_delete((uint8_t *)&s_app, UUID_SIZE));
  prv_insert(&s_app, 0, APP_DB_LEGACY_ENTRY_SIZE);
  cl_assert(!app_db_microphone_granted(&s_app));
}

void test_mic_capture__refused_while_streaming(void) {
  prv_snapshot(&s_app, nullptr);
  // Includes a stream still waiting for the phone, which doesn't hold the mic yet
  cl_assert(mic_manager_reserve(MicClientAppStream));
  cl_assert_equal_i(-MicCaptureStartErrBusy, mic_capture_service_start(PebbleTask_App));
  cl_assert(!s_running);
  mic_manager_release(MicClientAppStream);
  const int32_t session = mic_capture_service_start(PebbleTask_App);
  cl_assert(session > 0);
  cl_assert_equal_i(MicClientAppCapture, mic_manager_get_owner());
  // A stream can't reserve the mic under the capture
  cl_assert(!mic_manager_reserve(MicClientAppStream));
  mic_capture_service_stop(PebbleTask_App, (uint32_t)session);
  cl_assert_equal_i(MicClientNone, mic_manager_get_owner());
}

void test_mic_capture__malformed_metadata_does_not_grant_permission(void) {
  AppDBEntry entry = {.uuid = s_app, .permissions = APP_DB_PERMISSION_MICROPHONE};
  cl_assert_equal_i(
      -EINVAL, app_db_insert((uint8_t *)&s_other, UUID_SIZE, (uint8_t *)&entry, sizeof(entry)));
  cl_assert_equal_i(
      -EINVAL, app_db_insert((uint8_t *)&s_app, UUID_SIZE, (uint8_t *)&entry, sizeof(entry) - 1));
  cl_assert(!app_db_microphone_granted(&s_app));
}

void test_mic_capture__removing_app_metadata_revokes_capture(void) {
  uint32_t session = prv_start();
  cl_assert_equal_i(0, app_db_delete((uint8_t *)&s_app, UUID_SIZE));
  prv_stopped(session, MicCaptureStopReasonPermissionRevoked);
}

void test_mic_capture__driver_failure_leaves_no_active_capture(void) {
  prv_snapshot(&s_app, nullptr);
  s_driver_fails = true;
  cl_assert_equal_i(-MicCaptureStartErrUnavailable, mic_capture_service_start(PebbleTask_App));
  cl_assert_equal_i(MicClientNone, mic_manager_get_owner());
  cl_assert(!s_running);
}

void test_mic_capture__retry_after_both_frame_notifications_fail(void) {
  s_largest_free = 16384;
  const uint32_t session = prv_start();
  fake_event_set_try_put_fails(true);
  prv_deliver(1);
  prv_deliver(2);
  prv_deliver(3);
  cl_assert_equal_i(0, fake_event_get_count());
  fake_event_set_try_put_fails(false);
  prv_deliver(4);
  cl_assert_equal_i(1, fake_event_get_count());
  cl_assert_equal_i(session, fake_event_get_last().mic_capture.session);
  int16_t samples[320];
  cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, session, samples));
  cl_assert_equal_i(1, samples[0]);
  cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, session, samples));
  cl_assert_equal_i(2, samples[0]);
  cl_assert_equal_i(0, mic_capture_service_read(PebbleTask_App, session, samples));
}

void test_mic_capture__lost_notification_is_repeated_only_after_25_drops(void) {
  s_largest_free = 16384;
  const uint32_t session = prv_start();
  prv_deliver(1);
  prv_deliver(2);
  for (int i = 0; i < 24; i++)
    prv_deliver(3);
  cl_assert_equal_i(1, fake_event_get_count());
  prv_deliver(4);
  cl_assert_equal_i(2, fake_event_get_count());
  for (int i = 0; i < 24; i++)
    prv_deliver(5);
  cl_assert_equal_i(2, fake_event_get_count());
  int16_t samples[320];
  cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, session, samples));
  prv_deliver(6);
  prv_deliver(7);
  cl_assert_equal_i(3, fake_event_get_count());
  mic_capture_service_stop(PebbleTask_App, session);
  prv_start();
  prv_deliver(8);
  prv_deliver(9);
  prv_deliver(10);
  cl_assert_equal_i(4, fake_event_get_count());
}

void test_mic_capture__delayed_app_receives_a_burst_in_order_across_wrap(void) {
  const uint32_t session = prv_start();
  int16_t samples[320];
  for (int pass = 0; pass < 3; pass++) {
    for (int i = 0; i < 9; i++) {
      prv_deliver(10 * pass + i);
    }
    for (int i = 0; i < 9; i++) {
      cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, session, samples));
      cl_assert_equal_i(10 * pass + i, samples[0]);
      cl_assert_equal_i(10 * pass + i, samples[319]);
    }
    cl_assert_equal_i(0, mic_capture_service_read(PebbleTask_App, session, samples));
  }
}

void test_mic_capture__a_full_queue_retries_without_overwriting_unread_audio(void) {
  const uint32_t session = prv_start();
  int16_t samples[320];
  fake_event_set_try_put_fails(true);
  for (int i = 0; i < 11; i++) {
    prv_deliver(i);
  }
  cl_assert_equal_i(0, fake_event_get_count());
  fake_event_set_try_put_fails(false);
  prv_deliver(11);
  cl_assert_equal_i(1, fake_event_get_count());
  for (int i = 0; i < 10; i++) {
    cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, session, samples));
    cl_assert_equal_i(i, samples[0]);
  }
  cl_assert_equal_i(0, mic_capture_service_read(PebbleTask_App, session, samples));
}

void test_mic_capture__smaller_queue_if_the_larger_allocation_fails(void) {
  prv_snapshot(&s_app, nullptr);
  fake_malloc_set_largest_free_block(2048);
  const int32_t session = mic_capture_service_start(PebbleTask_App);
  cl_assert(session > 0);
  prv_deliver(1);
  prv_deliver(2);
  prv_deliver(3);
  int16_t samples[320];
  for (int i = 1; i <= 2; i++) {
    cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, session, samples));
    cl_assert_equal_i(i, samples[0]);
  }
  cl_assert_equal_i(0, mic_capture_service_read(PebbleTask_App, session, samples));
  mic_capture_service_stop(PebbleTask_App, session);
  fake_malloc_set_largest_free_block(1024);
  cl_assert_equal_i(-MicCaptureStartErrNoMemory, mic_capture_service_start(PebbleTask_App));
  cl_assert(!s_running);
}

void test_mic_capture__revoking_a_backlogged_capture_discards_every_frame(void) {
  const uint32_t session = prv_start();
  for (int i = 0; i < 10; i++) {
    prv_deliver(500 + i);
  }
  prv_snapshot(&s_other, nullptr);
  prv_stopped(session, MicCaptureStopReasonPermissionRevoked);
  s_largest_free = 16384;
  const uint32_t restarted = prv_start();
  int16_t samples[320];
  cl_assert_equal_i(0, mic_capture_service_read(PebbleTask_App, restarted, samples));
  prv_deliver(-1);
  cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, restarted, samples));
  cl_assert_equal_i(-1, samples[0]);
}

static EventedTimerCallback s_tick;
static unsigned s_delivered;
static AppInstallId s_foreground;
static bool s_no_timer;

AppInstallId app_manager_get_current_app_id(void) {
  return s_foreground;
}

EventedTimerID evented_timer_register(uint32_t ms, bool repeating, EventedTimerCallback cb,
                                      void *data) {
  cl_assert(!repeating && !data && !s_tick && ms == 1000);
  if (s_no_timer)
    return EVENTED_TIMER_INVALID_ID;
  s_tick = cb;
  return 1;
}

static void prv_advance(void) {
  EventedTimerCallback cb = s_tick;
  cl_assert(cb);
  s_tick = nullptr;
  cb(nullptr);
}

static void prv_alert(Uuid *id, NotificationType type) {
  cl_assert(!mic_capture_service_recording());
  cl_assert_equal_i(NotificationMobile, type);
  cl_assert_equal_i(++s_delivered, id->byte0);
}

void test_mic_capture__defer_alerts_until_exit_and_pause_again_on_restart(void) {
  s_delivered = 0;
  s_foreground = 1;
  cl_assert(!capture_alerts_defer(&s_app, NotificationMobile, prv_alert));
  uint32_t session = prv_start();
  cl_assert(capture_alerts_defer(&s_app, NotificationMobile, prv_alert));
  cl_assert(capture_alerts_defer(&s_app, NotificationMobile, prv_alert));
  cl_assert(capture_alerts_defer(&s_other, NotificationReminder, prv_alert));
  cl_assert(capture_alerts_defer(&s_other, NotificationMobile, prv_alert));
  capture_alerts_remove(&s_other, NotificationReminder);
  for (int i = 0; i < 600; ++i)
    prv_advance();
  cl_assert_equal_i(0, s_delivered);
  mic_capture_service_stop(PebbleTask_App, session);
  prv_advance();
  cl_assert_equal_i(0, s_delivered);
  s_foreground++;
  prv_advance();
  cl_assert_equal_i(1, s_delivered);
  prv_start();
  prv_advance();
  cl_assert_equal_i(1, s_delivered);
  mic_capture_service_stop_for_task(PebbleTask_App);
  for (int i = 0; i < 9; ++i)
    prv_advance();
  cl_assert_equal_i(2, s_delivered);
  cl_assert(!s_tick);
}

void test_mic_capture__alert_pressure_keeps_latest_ids_without_interrupting_capture(void) {
  s_no_timer = true;
  prv_start();
  cl_assert(capture_alerts_defer(&s_app, NotificationMobile, prv_alert));
  cl_assert(!s_tick);
  s_no_timer = false;
  for (unsigned i = 1; i <= 40; ++i) {
    Uuid id = {.byte0 = i};
    cl_assert(capture_alerts_defer(&id, NotificationMobile, prv_alert));
  }
  cl_assert(s_running);
  s_delivered = 8;
  mic_capture_service_handle_permission_changed(&s_app, false);
  s_foreground++;
  for (int i = 0; i < 32; ++i)
    prv_advance();
  cl_assert_equal_i(40, s_delivered);
  cl_assert(!s_tick);
}

void test_mic_capture__paired_capture_requires_grant_and_matching_read_size(void) {
  int16_t audio[MIC_MANAGER_PAIR_WORDS];
  cl_assert_equal_i(-MicCaptureStartErrPermissionDenied,
                    mic_capture_service_start_pair(PebbleTask_App));
  prv_snapshot(&s_app, nullptr);
  const int32_t session = mic_capture_service_start_pair(PebbleTask_App);
  cl_assert(session > 0);
  cl_assert_equal_i(MIC_MANAGER_PAIR_WORDS, s_buffer_len);
  prv_deliver(11);
  prv_deliver(12);
  cl_assert_equal_i(0, mic_capture_service_read(PebbleTask_App, session, audio));
  cl_assert_equal_i(0, mic_capture_service_read_pair(PebbleTask_Worker, session, audio));
  for (int j = 11; j <= 12; j++) {
    cl_assert_equal_i(MIC_MANAGER_PAIR_WORDS,
                      mic_capture_service_read_pair(PebbleTask_App, session, audio));
    for (unsigned i = 0; i < MIC_MANAGER_PAIR_WORDS; i++)
      cl_assert_equal_i(j, audio[i]);
  }
  prv_deliver(13);
  mic_capture_service_handle_permission_changed(&s_app, false);
  cl_assert_equal_i(0, mic_capture_service_read_pair(PebbleTask_App, session, audio));
  const uint32_t mono = prv_start();
  prv_deliver(15);
  cl_assert_equal_i(0, mic_capture_service_read_pair(PebbleTask_App, mono, audio));
  cl_assert_equal_i(320, mic_capture_service_read(PebbleTask_App, mono, audio));
  mic_capture_service_stop(PebbleTask_App, mono);
}
