/**
 * @file console.c
 * @brief Serve bounded line commands and stream completed files over J1 CDC.
 */
#include "factory.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static StaticTask_t s_task;
static StackType_t s_stack[6144 / sizeof(StackType_t)];
static uint8_t s_chunk[4096];

static bool reply(uint32_t session, const char *msg)
{
    return factory_cdc_write(session, msg, strlen(msg));
}

static bool list_files(uint32_t session)
{
    DIR *dir = opendir(RECORD_DIR);
    if (!dir) {
        if (errno == ENOENT) {
            return reply(session, "END\n");
        }
        factory_storage_fault();
        return reply(session, "ERR storage\n");
    }
    bool sent = true;
    while (sent) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno) {
                factory_storage_fault();
                sent = reply(session, "ERR storage\n");
                closedir(dir);
                return sent;
            }
            break;
        }
        if (!factory_record_number(entry->d_name, false)) {
            continue;
        }
        char path[80], line[64];
        snprintf(path, sizeof(path), RECORD_DIR "/%.14s", entry->d_name);
        struct stat info;
        if (stat(path, &info) != 0) {
            closedir(dir);
            factory_storage_fault();
            return reply(session, "ERR storage\n");
        }
        if (!S_ISREG(info.st_mode)) {
            continue;
        }
        snprintf(line, sizeof(line), "FILE %.14s %lld\n", entry->d_name, (long long)info.st_size);
        sent = reply(session, line);
    }
    closedir(dir);
    return sent && reply(session, "END\n");
}

static bool get_file(uint32_t session, const char *name)
{
    if (!factory_record_number(name, false)) {
        return reply(session, "ERR invalid name\n");
    }
    char path[80], header[48];
    snprintf(path, sizeof(path), RECORD_DIR "/%s", name);
    struct stat info;
    if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
        return reply(session, "ERR file unavailable\n");
    }
    FILE *file = fopen(path, "rb");
    if (!file) {
        return reply(session, "ERR file unavailable\n");
    }
    snprintf(header, sizeof(header), "DATA %lld\n", (long long)info.st_size);
    bool sent = reply(session, header);
    off_t remaining = info.st_size;
    while (sent && remaining > 0) {
        size_t count = remaining > (off_t)sizeof(s_chunk) ? sizeof(s_chunk) : (size_t)remaining;
        if (fread(s_chunk, 1, count, file) != count) {
            factory_storage_fault();
            sent = false;
            break;
        }
        sent = factory_cdc_write(session, s_chunk, count);
        remaining -= count;
    }
    fclose(file);
    return sent && reply(session, "\nEND\n");
}

static bool command(uint32_t session, const char *line)
{
    if (strcmp(line, "ping") == 0) {
        return reply(session, "pong\n");
    }
    factory_status_t state = factory_status_read();
    if (strcmp(line, "status") == 0) {
        char msg[320];
#if CONFIG_WT_FACTORY_ENABLE_SD_RECORDING
        const char *enabled = "true";
        const char *offline = state.paused ? "paused" : "record";
#else
        const char *enabled = "false";
        const char *offline = "monitor";
#endif
        snprintf(msg, sizeof(msg),
                 "{\"mode\":\"%s\",\"recording_enabled\":%s,\"paused\":%s,\"camera_ok\":%s,"
                 "\"sd_ok\":%s,\"recorded_frames\":%" PRIu32 ",\"completed_segments\":%" PRIu32
                 ",\"filename\":\"%s\",\"free_heap\":%" PRIu32 "}\n",
                 state.usb ? "usb" : offline, enabled, state.paused ? "true" : "false",
                 state.camera_ok ? "true" : "false", state.sd_ok ? "true" : "false", state.recorded_frames,
                 state.completed_segments, state.filename, esp_get_free_heap_size());
        return reply(session, msg);
    }
    if (!state.usb || !state.sd_ok) {
        return reply(session, "ERR storage unavailable\n");
    }
    if (strcmp(line, "list") == 0) {
        return list_files(session);
    }
    if (strncmp(line, "get ", 4) == 0) {
        return get_file(session, line + 4);
    }
    return reply(session, "ERR unknown command\n");
}

static void console_task(void *arg)
{
    (void)arg;
    char line[64];
    size_t used = 0;
    uint32_t previous = 0, failed = 0;
    bool discard = false;
    for (;;) {
        uint32_t session = factory_cdc_session();
        if (session != previous) {
            used = 0;
            discard = false;
            previous = session;
        }
        uint8_t bytes[64];
        size_t count = (session && session != failed) ? factory_cdc_read(bytes, sizeof(bytes)) : 0;
        for (size_t i = 0; i < count; ++i) {
            if (bytes[i] == '\n') {
                line[used] = 0;
                bool ok = discard ? reply(session, "ERR invalid command\n") : command(session, line);
                discard = false;
                used = 0;
                /* After a short binary transfer require a fresh DTR session to reframe. */
                if (!ok) {
                    failed = session;
                    break;
                }
            } else if (bytes[i] != '\r') {
                if (used == sizeof(line) - 1 || bytes[i] < 32 || bytes[i] > 126) {
                    discard = true;
                } else {
                    line[used++] = (char)bytes[i];
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(4));
    }
}

esp_err_t factory_console_start(void)
{
    return xTaskCreateStaticPinnedToCore(console_task, "factory_cdc", sizeof(s_stack), NULL, 3, s_stack,
                                         &s_task, 1)
               ? ESP_OK
               : ESP_ERR_NO_MEM;
}
