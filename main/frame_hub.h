#pragma once

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

namespace FrameHub {

// Single-capture, multi-consumer JPEG frame distribution hub.
// Eliminates double camera captures when both Web MJPEG and TFT live view are active.
esp_err_t init();

// Register/unregister active streaming consumers (starts/stops capture task automatically)
void web_consumer_enter();
void web_consumer_exit();
void tft_consumer_set_active(bool active);
bool is_capture_active();

// Copies the next unread JPEG frame (with seq > last_seq) into caller's buffer.
// Blocks up to timeout_ms waiting for a new frame.
// Returns true if a new frame was copied; updates last_seq, out_len, out_width, out_height, out_ts_us.
bool wait_next_frame(uint32_t &last_seq,
                     uint8_t *dst_buf, size_t dst_cap,
                     size_t &out_len, uint16_t &out_width, uint16_t &out_height,
                     int64_t &out_ts_us, uint32_t timeout_ms);

// Store & retrieve the latest captured still photo in PSRAM (for TFT "Last Photo" mode)
void store_last_photo(const uint8_t *jpg, size_t len);
bool copy_last_photo(uint8_t *dst_buf, size_t dst_cap, size_t &out_len);
bool has_last_photo();

} // namespace FrameHub
