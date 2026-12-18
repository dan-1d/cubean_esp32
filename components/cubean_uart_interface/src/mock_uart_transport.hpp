/*
 * Synthetic roaster link for the on-device roast simulator (Transport::Mock,
 * private header).
 *
 * Touches no UART peripheral and no GPIOs: a FreeRTOS task emits a ramping
 * bean-temperature profile as valid Cubean status frames so the TC4 host paths
 * (BLE/HiBean and USB-Serial/Artisan) can be validated (and the device
 * discovered by a scanner) without the roaster connected. See
 * CONFIG_CUBEAN_ROASTSIM_ENABLE.
 */
#pragma once

#include <cstddef>
#include <cstdint>

#include "cubean_frames.hpp"
#include "cubean_mock_roaster.hpp"
#include "cubean_uart_interface.hpp"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace cubean
{

class MockUartInterface : public CubeanUartInterface
{
  public:
    bool start(const CubeanUartConfig &config) override;
    void stop() override;
    bool send(const ControllerToRoasterFrame &frame) override;
    bool can_transmit() const override
    {
        return false;
    }
    bool monitoring_panel() const override
    {
        // The mock emits a synthetic factory-panel stream. Report it as the
        // panel tap in monitor-only mode so the TC4 status line echoes the
        // simulated heat/fan setpoints (roast: 100/20, cooling: 0/100).
        return config_.mock_emit_panel && config_.mode == Mode::MonitorOnly;
    }

  private:
    static void task_entry(void *arg);
    void loop();
    void publish_panel(const MockSample &sample);
    void publish_status(const MockSample &sample);

    CubeanUartConfig config_{};
    TaskHandle_t task_ = nullptr;
    volatile bool running_ = false;
    volatile bool exited_ = false;
    MockRoasterProfile profile_{};
    std::uint32_t elapsed_ms_ = 0;
};

} // namespace cubean
