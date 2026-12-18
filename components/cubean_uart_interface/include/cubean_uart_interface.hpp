/*
 * User-facing interface for the Cubean roaster UART link.
 *
 * The interface owns the UART peripheral, runs a FreeRTOS RX task, and passes
 * decoded frame objects to/from application code. Timing is owned by the caller:
 * the component only sends the frames it is given and delivers the frames it
 * receives.
 *
 */
#pragma once

#include <memory>

#include "cubean_frames.hpp"
#include "cubean_uart_config.hpp"

namespace cubean
{

/*
 * Receives validated frames. Callbacks run in the UART RX task context, so
 * implementations must not block. In Mode::MonitorOnly the two channels run in
 * separate RX tasks, so the listener must be re-entrant.
 */
class IFrameListener
{
  public:
    virtual ~IFrameListener() = default;

    // Roaster -> Controller status frame (roaster channel, as in full control).
    virtual void on_roaster_frame(const RoasterToControllerFrame &frame) = 0;

    // Controller -> Roaster control frame observed on the factory panel line
    // (panel channel, Mode::MonitorOnly only). Default no-op so full-control
    // listeners do not need to implement it.
    virtual void on_control_frame(const ControllerToRoasterFrame &frame)
    {
    }
};

/*
 * Abstract UART interface. Construct a concrete implementation with create().
 */
class CubeanUartInterface
{
  public:
    virtual ~CubeanUartInterface() = default;

    // Configure, install the driver(s) and start the RX task(s). Returns false on
    // any uart_* error. Calling start() twice is a no-op that returns true.
    virtual bool start(const CubeanUartConfig &config) = 0;

    // Stop the RX task(s) and delete the driver(s). Safe to call when not started.
    virtual void stop() = 0;

    // Serialise and transmit one control frame. Safe to call from any task.
    // Always returns false in Mode::MonitorOnly, where the TX line is unassigned.
    virtual bool send(const ControllerToRoasterFrame &frame) = 0;

    // True when the interface owns the roaster TX line (Mode::FullControl).
    virtual bool can_transmit() const = 0;

    // True while the factory-panel RX channel is running (Mode::MonitorOnly).
    virtual bool monitoring_panel() const = 0;

    // Register (or clear, with nullptr) the frame listener. Not thread-safe with
    // respect to a concurrently running RX task; set it before start().
    void set_listener(IFrameListener *listener)
    {
        listener_ = listener;
    }

    // Factory: Transport::Pins -> HardwareUartInterface,
    //          Transport::SerialPort -> QemuUartInterface.
    static std::unique_ptr<CubeanUartInterface> create(const CubeanUartConfig &config);

  protected:
    IFrameListener *listener_ = nullptr;
};

} // namespace cubean
