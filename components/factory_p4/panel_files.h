/** @file panel_files.h
 *  @brief SD browser and photo viewer, called from the LVGL owner task.
 */
#pragma once

/** Load the SD browser. back() restores the dashboard when the browser is closed. */
void panel_files_open(void (*back)(void));
void panel_files_close(void);
