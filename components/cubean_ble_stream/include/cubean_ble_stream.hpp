/*
 * BLE transport for the HiBean/TC4 stream.
 *
 * Owns a NimBLE GATT server that exposes the Nordic UART Service (NUS) with the
 * reference UUIDs, advertises, tracks subscription state and pushes notifications
 * on the TX characteristic. Inbound NUS RX writes are delivered to the listener
 * from a dedicated task (never from the NimBLE host task), mirroring the
 * reference firmware's BLE write queue.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "cubean_ble_config.hpp"

namespace cubean
{

/*
 * Receives NUS traffic. Callbacks run in the component's dispatch/notify task,
 * so implementations may format strings but must not block for long.
 */
class IBleEventListener
{
  public:
    virtual ~IBleEventListener() = default;

    // A central wrote `len` bytes to the NUS RX characteristic.
    virtual void on_command(const std::uint8_t *data, std::size_t len) = 0;

    // A central (un)subscribed to NUS TX notifications.
    virtual void on_subscribe(bool subscribed) = 0;

    virtual void on_connect() = 0;
    virtual void on_disconnect() = 0;
};

/*
 * Abstract BLE stream. Construct the NimBLE-backed implementation with create().
 * When Bluetooth is disabled in Kconfig create() returns nullptr.
 */
class BleStream
{
  public:
    virtual ~BleStream() = default;

    // Factory: NimBLE implementation, or nullptr when CONFIG_BT_ENABLED is off.
    static std::unique_ptr<BleStream> create(const BleStreamConfig &config);

    // Bring up the NimBLE host, register the NUS GATT service and advertise.
    virtual bool start() = 0;

    // Stop advertising, stop the host and release resources. Idempotent.
    virtual void stop() = 0;

    // True when a central is connected and subscribed to NUS TX notifications.
    virtual bool ready() const = 0;

    // Negotiated ATT MTU (falls back to the configured preferred MTU).
    virtual std::uint16_t mtu() const = 0;

    // Send one message, chunked to mtu - 3 bytes and notified on NUS TX.
    // Safe to call from any task; returns false when the peer is not ready.
    virtual bool notify(const std::uint8_t *data, std::size_t len) = 0;

    void set_listener(IBleEventListener *listener)
    {
        listener_ = listener;
    }

  protected:
    IBleEventListener *listener_ = nullptr;
};

} // namespace cubean
