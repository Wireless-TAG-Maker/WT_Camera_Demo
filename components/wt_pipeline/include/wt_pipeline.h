/**
 * @file wt_pipeline.h
 * @brief Stream processor interfaces used by the factory JPEG encoder and AVI muxer.
 * @copyright Copyright (c) 2026, Wireless-Tag. All rights reserved.
 *
 * Adapted from the Wireless-Tag pipeline interface for direct use by the
 * factory capture and recording tasks.
 */

#pragma once

#include <stddef.h>
#include "esp_err.h"

/** A borrowed byte span. An empty span has a NULL pointer and zero size. */
typedef struct {
    const void *data;
    size_t size;
} wt_pipeline_data_t;

/** Lifecycle callbacks execute synchronously with a caller-owned context. */
typedef struct {
    void *context;
    esp_err_t (*open)(void *context);
    esp_err_t (*close)(void *context);
} wt_pipeline_node_t;

typedef enum {
    WT_PIPELINE_STREAM_OUTPUT,
    WT_PIPELINE_STREAM_NEED_INPUT,
    WT_PIPELINE_STREAM_DRAINED,
} wt_pipeline_stream_result_t;

typedef struct {
    /** Consume or copy the complete input. The borrow ends when push returns. */
    esp_err_t (*push)(void *context, const wt_pipeline_data_t *input);
    /** Borrow one output at a time until the node needs input or is drained. */
    esp_err_t (*pull)(void *context, wt_pipeline_data_t *output, wt_pipeline_stream_result_t *result);
    /** End the input stream. Continue calling pull until it reports DRAINED. */
    esp_err_t (*finish)(void *context);
} wt_pipeline_stream_ops_t;

typedef struct {
    wt_pipeline_node_t node;
    esp_err_t (*process)(void *context, const wt_pipeline_data_t *input, wt_pipeline_data_t *output);
    const wt_pipeline_stream_ops_t *stream;
} wt_pipeline_processor_t;
