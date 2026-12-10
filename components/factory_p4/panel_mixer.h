/**
 * @file panel_mixer.h
 * @brief Three-channel controls for the factory status LED.
 */
#pragma once

#include "lvgl.h"
#include "wt_bsp_rgb.h"

/** Create the mixer on the P4 dashboard before publishing LED colors. */
void panel_mixer_create(lv_obj_t *root);

/** Update the mixer title in the current display language. */
void panel_mixer_refresh_language(void);

/** Reflect a color already applied to the LED, from the dashboard's owner task. */
void panel_mixer_show_color(wt_bsp_rgb_color_t color);
