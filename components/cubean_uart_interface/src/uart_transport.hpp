/*
 * Private implementation details for the Cubean UART interface.
 *
 * Not installed as a public header: it pulls in FreeRTOS types, which the public
 * API deliberately avoids.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

#include "cubean_frame_parser.hpp"
#include "cubean_uart_interface.hpp"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

namespace cubean
{

/*
 * One RX-only UART: owns the driver, the RX event queue, the RX task and the
 * per-port deframer.
 *
 * The owner supplies the pin-binding hook (so the QEMU transport can skip the
 * GPIO matrix) and a frame sink that is invoked in the RX task context for
 * every complete, checksum-valid frame.
 */
class UartRxChannel
{
  public:
    using FrameCallback = std::function<void(const std::array<std::uint8_t, FRAME_LEN> &)>;
    using PinBinder = std::function<bool(int port)>;

    // Configure the UART, bind its pins, install the driver and start the RX
    // task. Returns false on any uart_* error, leaving nothing installed.
    bool start(const char *task_name, int port, const CubeanUartConfig &config, int rx_buffer_size, int tx_buffer_size,
               const PinBinder &bind_pins, FrameCallback on_frame);

    // Stop the RX task and delete the driver. Safe to call when not started.
    void stop();

    bool running() const
    {
        return running_;
    }

  private:
    static void task_entry(void *arg);
    void loop();
    void process_bytes(const std::uint8_t *data, std::size_t len);

    int port_ = -1;
    QueueHandle_t event_queue_ = nullptr;
    TaskHandle_t task_ = nullptr;
    volatile bool running_ = false;
    volatile bool exited_ = false;
    FrameParser parser_;
    FrameCallback on_frame_{};
};

/*
 * Shared base for both transports: owns the roaster RX channel (plus TX in full
 * control) and, in monitor-only mode, the factory-panel RX channel. Concrete
 * subclasses only decide how the pins are wired.
 */
class UartTransportBase : public CubeanUartInterface
{
  public:
    bool start(const CubeanUartConfig &config) override;
    void stop() override;
    bool send(const ControllerToRoasterFrame &frame) override;
    bool can_transmit() const override
    {
        return can_transmit_;
    }
    bool monitoring_panel() const override
    {
        return panel_rx_.running();
    }

  protected:
    // Roaster channel pins, called after uart_param_config() and before
    // uart_driver_install(). Must leave TX unmapped in Mode::MonitorOnly.
    virtual bool configure_pins(int port, const CubeanUartConfig &config) = 0;

    // Panel channel pins (Mode::MonitorOnly only): RX only, never TX. Returns
    // false on failure.
    virtual bool configure_panel_pins(int port, const CubeanUartConfig &config) = 0;

  private:
    void dispatch_roaster_frame(const std::array<std::uint8_t, FRAME_LEN> &raw);
    void dispatch_panel_frame(const std::array<std::uint8_t, FRAME_LEN> &raw);

    CubeanUartConfig config_{};
    int port_ = 1;
    UartRxChannel roaster_rx_;
    UartRxChannel panel_rx_;
    bool can_transmit_ = false;
    bool tx_disabled_warned_ = false;
};

// Hardware build: TX/RX assigned through the GPIO matrix.
class HardwareUartInterface : public UartTransportBase
{
  protected:
    bool configure_pins(int port, const CubeanUartConfig &config) override;
    bool configure_panel_pins(int port, const CubeanUartConfig &config) override;
};

// QEMU build: the emulated UART is bound to a serial chardev; no pin mapping.
class QemuUartInterface : public UartTransportBase
{
  protected:
    bool configure_pins(int port, const CubeanUartConfig &config) override;
    bool configure_panel_pins(int port, const CubeanUartConfig &config) override;
};

} // namespace cubean
