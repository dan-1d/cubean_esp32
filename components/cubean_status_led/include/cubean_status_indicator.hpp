/*
 * Roaster status indicator interface.
 *
 * Implemented by cubean_status_led and consumed by cubean_tc4_bridge. It is
 * deliberately independent of the WS2812 hardware so the bridge does not need
 * to know how the LED is driven.
 */
#pragma once

namespace cubean
{

class IStatusIndicator
{
  public:
    virtual ~IStatusIndicator() = default;

    // A valid roaster frame was received.
    virtual void on_roaster_data() = 0;

    // A BLE central connected or disconnected.
    virtual void on_bluetooth_connected(bool connected) = 0;

    // A command was received from the Artisan (USB-Serial) host.
    virtual void on_artisan_request() = 0;

    // A status line was sent back to the Artisan (USB-Serial) host.
    virtual void on_artisan_response() = 0;
};

} // namespace cubean
