/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <pbl/drivers/led/aw2016.h>
#include <pbl/kernel/delay.h>

#include <clar.h>

#define CFG 0x31U
#define PWM 0x34U

static struct pbl_led_aw2016_state s_state;
static const struct pbl_led_aw2016 s_ctrl = {.state = &s_state};
static uint8_t s_reg[256];
static unsigned int s_peak[3];
static unsigned int s_calls;
static unsigned int s_fail_at;
static bool s_ready;

void pbl_sleep_ms(uint32_t ms) {
  cl_assert(ms >= 1U);
  s_ready = true;
}

static unsigned int prv_level(unsigned int ch) {
  return s_reg[CFG + ch] * s_reg[PWM + ch];
}

int pbl_i2c_transfer(const struct pbl_i2c_dev *dev, struct pbl_i2c_msg *msgs, uint8_t num_msgs) {
  cl_assert(dev == &s_ctrl.i2c);
  if (++s_calls == s_fail_at) {
    return -EIO;
  }

  const uint8_t reg = msgs[0].buf[0];
  if (num_msgs == 2U) {
    cl_assert_equal_i(1, msgs[1].len);
    msgs[1].buf[0] = s_reg[reg];
    return 0;
  }

  cl_assert_equal_i(1, num_msgs);
  cl_assert_equal_i(2, msgs[0].len);
  const uint8_t value = msgs[0].buf[1];
  if (reg == 0x01U) {
    s_ready = false;
  } else {
    cl_assert(s_ready);
  }
  s_reg[reg] = value;
  for (unsigned int i = 0U; i < 3U; ++i) {
    if (s_peak[i] < prv_level(i)) {
      s_peak[i] = prv_level(i);
    }
  }
  return 0;
}

void test_aw2016__initialize(void) {
  s_state = (struct pbl_led_aw2016_state){0};
  memset(s_reg, 0, sizeof(s_reg));
  s_ready = false;
  s_calls = s_fail_at = 0;
}

static int prv_set(uint8_t brightness, uint32_t color) {
  memset(s_peak, 0, sizeof(s_peak));
  return pbl_led_aw2016_ops.set(&s_ctrl.led, brightness, color);
}

void test_aw2016__dimming_preserves_each_channel(void) {
  for (unsigned int color = 0; color <= 255U; ++color) {
    const uint32_t rgb = (color << 16) | ((255U - color) << 8) | (color / 2U);
    unsigned int previous[3] = {0};
    for (unsigned int brightness = 1; brightness <= 255U; ++brightness) {
      cl_assert_equal_i(0, prv_set(brightness, rgb));
      for (unsigned int ch = 0; ch < 3U; ++ch) {
        const unsigned int level = ((rgb >> (16U - 8U * ch)) & 0xffU) * brightness / 255U;
        const unsigned int target = 15U * level;
        const unsigned int actual = prv_level(ch);
        cl_assert(actual >= previous[ch] && actual <= target && target - actual < 15U);
        cl_assert_equal_i((level + 16U) / 17U, s_reg[CFG + ch]);
        previous[ch] = actual;
      }
    }
  }
}

void test_aw2016__intermediate_writes_do_not_flash(void) {
  for (unsigned int from = 0; from <= 255U; ++from) {
    for (unsigned int to = 0; to <= 255U; ++to) {
      cl_assert_equal_i(0, prv_set(255, from * 0x010101U));
      cl_assert_equal_i(0, prv_set(255, to * 0x010101U));
      for (unsigned int ch = 0; ch < 3U; ++ch) {
        cl_assert(s_peak[ch] <= 15U * (from > to ? from : to));
      }
    }
  }
}

void test_aw2016__off_refresh_and_color(void) {
  cl_assert_equal_i(0, prv_set(64, 0xffbfa2));
  cl_assert_equal_i(4, s_reg[CFG]);
  cl_assert_equal_i(240, s_reg[PWM]);
  cl_assert_equal_i(3, s_reg[CFG + 1]);
  cl_assert_equal_i(235, s_reg[PWM + 1]);
  cl_assert_equal_i(3, s_reg[CFG + 2]);
  cl_assert_equal_i(200, s_reg[PWM + 2]);
  cl_assert_equal_i(0, prv_set(0, 0xffffff));
  cl_assert_equal_i(2, s_reg[1]);
  cl_assert(!s_state.enabled);
  cl_assert_equal_i(0, prv_set(255, 0x0000ff));
  memset(s_reg, 0, sizeof(s_reg));
  cl_assert_equal_i(0, pbl_led_aw2016_ops.refresh(&s_ctrl.led, 255, 0x0000ff));
  cl_assert_equal_i(0, prv_level(0));
  cl_assert_equal_i(0, prv_level(1));
  cl_assert_equal_i(15 * 255, prv_level(2));
  cl_assert_equal_i(1, s_reg[4]);
  cl_assert_equal_i(15, s_reg[0x30]);
}

void test_aw2016__failed_change_recovers(void) {
  for (unsigned int fail = 1U; fail <= 6U; ++fail) {
    cl_assert_equal_i(0, prv_set(255, 0xff0112));
    s_fail_at = s_calls + fail;
    cl_assert_equal_i(-EIO, prv_set(255, 0x02ff00));
    cl_assert_equal_i(0, prv_set(255, 0x0111ff));
    cl_assert_equal_i(15, prv_level(0));
    cl_assert_equal_i(255, prv_level(1));
    cl_assert_equal_i(15 * 255, prv_level(2));
  }
}

void test_aw2016__retry_after_interrupted_enable(void) {
  for (unsigned int fail = 1; fail <= 12U; ++fail) {
    cl_assert_equal_i(0, prv_set(0, 0xffffff));
    s_fail_at = s_calls + fail;
    cl_assert_equal_i(-EIO, prv_set(255, 0x0112ff));
    cl_assert(!s_state.enabled);
    cl_assert_equal_i(0, prv_set(255, 0xff1101));
    cl_assert_equal_i(15 * 255, prv_level(0));
    cl_assert_equal_i(255, prv_level(1));
    cl_assert_equal_i(15, prv_level(2));
  }
}

void test_aw2016__small_fades_only_update_duty(void) {
  cl_assert_equal_i(0, prv_set(16, 0xffffff));
  const unsigned int before = s_calls;
  cl_assert_equal_i(0, prv_set(15, 0xffffff));
  cl_assert_equal_i(3, s_calls - before);
  for (unsigned int ch = 0; ch < 3; ++ch) {
    cl_assert_equal_i(1, s_reg[CFG + ch]);
    cl_assert_equal_i(225, s_reg[PWM + ch]);
  }
}
