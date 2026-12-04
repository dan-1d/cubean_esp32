/*
 * Private implementation details for the Cubean UART interface.
 *
 * Not installed as a public header: it pulls in FreeRTOS types, which the public
 * API deliberately avoids.
 */
#pragma once

#include <cstddef>
#include <cstdint>

#include "cubean_frame_parser.hpp"
#include "cubean_uart_interface.hpp"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

namespace cubean
{

/*
 * Shared base for both transports: owns the UART driver, the RX event queue and
 * the RX FreeRTOS task. Concrete subclasses only decide how the pins are wired.
 */
class UartTransportBase : public CubeanUartInterface
{
  public:
    bool start(const CubeanUartConfig &config) override;
    void stop() override;
    bool send(const ControllerToRoasterFrame &frame) override;

  protected:
    // Transport-specific pin wiring, called after uart_param_config() and before
    // uart_driver_install(). Returns false on failure.
    virtual bool configure_pins(int port, const CubeanUartConfig &config) = 0;

  private:
    static void rx_task_entry(void *arg);
    void rx_loop();
    void process_bytes(const std::uint8_t *data, std::size_t len);

    CubeanUartConfig config_{};
    int port_ = 1;
    QueueHandle_t event_queue_ = nullptr;
    TaskHandle_t task_ = nullptr;
    volatile bool running_ = false;
    volatile bool exited_ = false;
    FrameParser parser_;
};

// Hardware build: TX/RX assigned through the GPIO matrix.
class HardwareUartInterface : public UartTransportBase
{
  protected:
    bool configure_pins(int port, const CubeanUartConfig &config) override;
};

// QEMU build: the emulated UART is bound to a serial chardev; no pin mapping.
class QemuUartInterface : public UartTransportBase
{
  protected:
    bool configure_pins(int port, const CubeanUartConfig &config) override;
};

} // namespace cubean
