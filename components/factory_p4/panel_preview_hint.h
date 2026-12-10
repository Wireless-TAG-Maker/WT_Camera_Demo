/**
 * @file panel_preview_hint.h
 * @brief Bilingual fullscreen hint shared by the dashboard and the video compositor.
 */
#pragma once

#include "lvgl.h"

lv_obj_t *panel_preview_hint_create(lv_obj_t *viewfinder);
void panel_preview_hint_set_text(lv_obj_t *canvas, const char *text);
