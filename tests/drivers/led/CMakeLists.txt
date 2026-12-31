# SPDX-License-Identifier: Apache-2.0

pbl_clar_test(test_aw2016
  SOURCES
    drivers/led/aw2016.c
  DEFINES
    CONFIG_DRIVER_LED_LOG_LEVEL=0
)
