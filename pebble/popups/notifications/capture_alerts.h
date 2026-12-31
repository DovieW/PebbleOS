/* SPDX-FileCopyrightText: 2026 Dovie Weinstock */
/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <pebble/services/notifications/notification_types.h>

// KernelMain only. The database owns the contents throughout capture.
typedef void (*CaptureAlertPresent)(Uuid *id, NotificationType type);
bool capture_alerts_defer(const Uuid *id, NotificationType type, CaptureAlertPresent present);
void capture_alerts_remove(const Uuid *id, NotificationType type);
