#pragma once

#include <string>

namespace GpioDiagnostics {

// Runs full hardware diagnostics across ALL 49 GPIOs (0..48) of ESP32-S3-WROOM N16R8:
// - Free GPIOs: active pull-up/pull-down stuck test + open-drain pin-to-pin short scan
// - Camera D0..D7: non-destructive live JPEG bit-correlation short & stuck-pin test
// - Camera control / microSD / LED: functional status & logic level
// - Flash / Octal PSRAM (26..37), USB (19,20), UART (43,44): safely marked RESERVED (untouched)
std::string run_full_diagnostics_json();

} // namespace GpioDiagnostics
