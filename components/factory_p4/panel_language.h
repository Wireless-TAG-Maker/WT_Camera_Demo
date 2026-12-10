/** @file panel_language.h
 *  @brief Display language shared by the startup screen and the P4 panel task.
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

void panel_language_load(void);
bool panel_language_english(void);
/** Apply the new language after committing it to NVS. */
esp_err_t panel_language_set(bool english);
const char *panel_text(const char *zh, const char *en);
