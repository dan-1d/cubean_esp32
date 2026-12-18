/*
 * Roaster status LED built on the generic led_control_ws2812 driver.
 */
#pragma once

#include <memory>

#include "cubean_status_indicator.hpp"
#include "cubean_status_led_policy.hpp"

namespace cubean
{

/*
 * Owns the status-LED task and a generic WS2812 driver. Event methods are
 * thread-safe and may be called from UART/BLE/USB task contexts.
 */
class StatusLed : public IStatusIndicator
{
  public:
    static std::unique_ptr<StatusLed> create(const StatusLedConfig &config);
    ~StatusLed() override;

    StatusLed(const StatusLed &) = delete;
    StatusLed &operator=(const StatusLed &) = delete;

    // Start the WS2812 driver, show purple, and start the slot task.
    bool start();

    // Stop the slot task and release the WS2812 driver. Idempotent.
    void stop();

    void on_roaster_data() override;
    void on_bluetooth_connected(bool connected) override;
    void on_artisan_request() override;
    void on_artisan_response() override;

  private:
    explicit StatusLed(const StatusLedConfig &config);

    static void task_entry(void *arg);
    void loop();

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace cubean
