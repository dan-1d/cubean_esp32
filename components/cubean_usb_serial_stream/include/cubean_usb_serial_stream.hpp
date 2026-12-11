/*
 * Direct USB-Serial/JTAG transport for the TC4/HiBean stream.
 *
 * Exposes the ESP32-S3's native USB-Serial/JTAG peripheral as a bidirectional
 * TC4/HiBean byte transport: Artisan Scope (TC4 mode) opens the host serial port
 * (/dev/ttyACM0 / COMx) and exchanges the same ASCII lines HiBean uses over BLE.
 * It implements ITc4Transport, so cubean_tc4_bridge drives it unchanged.
 *
 * On a target without the USB-Serial/JTAG peripheral create() returns nullptr,
 * mirroring the BLE stream's null factory. (The ESP32-S3 always has it, so under
 * QEMU the real implementation is linked but simply never started.)
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "cubean_usb_serial_config.hpp"
#include "tc4_transport.hpp"

namespace cubean
{

class UsbSerialStream : public ITc4Transport
{
  public:
    virtual ~UsbSerialStream() = default;

    // Factory: native USB-Serial/JTAG implementation, or nullptr when
    // SOC_USB_SERIAL_JTAG_SUPPORTED is not set.
    static std::unique_ptr<UsbSerialStream> create(const UsbSerialConfig &config);

    // Install the USB-Serial/JTAG driver and start the RX task.
    virtual bool start() = 0;

    // Stop the RX task and uninstall the driver. Idempotent.
    virtual void stop() = 0;

    // ITc4Transport: this link is the Artisan/USB host link.
    TransportKind kind() const override
    {
        return TransportKind::UsbSerial;
    }
};

} // namespace cubean
