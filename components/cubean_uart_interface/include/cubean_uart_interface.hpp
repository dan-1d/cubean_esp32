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
 * Receives validated Roaster -> Controller frames. Callbacks run in the UART RX
 * task context, so implementations must not block.
 */
class IFrameListener
{
  public:
    virtual ~IFrameListener() = default;
    virtual void on_roaster_frame(const RoasterToControllerFrame &frame) = 0;
};

/*
 * Abstract UART interface. Construct a concrete implementation with create().
 */
class CubeanUartInterface
{
  public:
    virtual ~CubeanUartInterface() = default;

    // Configure, install the driver and start the RX task. Returns false on any
    // uart_* error. Calling start() twice is a no-op that returns true.
    virtual bool start(const CubeanUartConfig &config) = 0;

    // Stop the RX task and delete the driver. Safe to call when not started.
    virtual void stop() = 0;

    // Serialise and transmit one control frame. Safe to call from any task.
    virtual bool send(const ControllerToRoasterFrame &frame) = 0;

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
