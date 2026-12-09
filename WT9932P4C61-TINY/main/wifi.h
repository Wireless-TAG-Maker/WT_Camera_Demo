/** @file wifi.h
 *  @brief Factory radio interface backed by the onboard ESP32-C61.
 */
#pragma once

#include "factory_p4.h"

/** Static radio service used throughout the firmware lifetime. */
extern const factory_radio_t factory_c61_radio;
