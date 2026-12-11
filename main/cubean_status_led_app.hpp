/*
 * Application-level status LED instance.
 *
 * Kept in main/ because it composes cubean_status_led with the Kconfig values
 * and provides the single instance the bridge attaches to.
 */
#pragma once

#include "cubean_status_indicator.hpp"

namespace cubean
{

// Create and start the global status LED. Returns false when disabled or when
// the WS2812 driver/task could not be started.
bool start_status_led();

// Global indicator, or nullptr when the status LED is disabled/unavailable.
IStatusIndicator *status_indicator();

} // namespace cubean
