/*
 * Synthetic roaster link for BLE bring-up (Transport::Mock, private header).
 *
 * Touches no UART peripheral and no GPIOs: a FreeRTOS task emits a ramping
 * bean-temperature profile as valid Cubean status frames so the BLE / TC4-HiBean
 * path can be validated (and the device discovered by a scanner) without the
 * roaster connected. See CONFIG_CUBEAN_BLE_DUMMY_SOURCE.
 */
#pragma once

#include <cstddef>
#include <cstdint>

#include "cubean_frames.hpp"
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
        return false;
    }

  private:
    static void task_entry(void *arg);
    void loop();
    void publish(std::uint16_t temperature_raw);

    CubeanUartConfig config_{};
    TaskHandle_t task_ = nullptr;
    volatile bool running_ = false;
    volatile bool exited_ = false;
    std::size_t profile_index_ = 0;
};

} // namespace cubean
