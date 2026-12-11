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
#include "tc4_transport.hpp"

namespace cubean
{

/*
 * Receives NUS traffic. Callbacks run in the component's dispatch/notify task,
 * so implementations may format strings but must not block for long.
 *
 * It is an ITc4TransportListener so the same bridge (cubean_tc4_bridge) can
 * serve both this BLE transport and the direct USB-Serial transport; BLE merely
 * adds the subscription-state callback.
 */
class IBleEventListener : public ITc4TransportListener
{
  public:
    // A central (un)subscribed to NUS TX notifications.
    void on_subscribe(bool subscribed) override = 0;
};

/*
 * Abstract BLE stream. Construct the NimBLE-backed implementation with create().
 * When Bluetooth is disabled in Kconfig create() returns nullptr.
 */
class BleStream : public ITc4Transport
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
    bool ready() const override = 0;

    // ITc4Transport: this link is the Bluetooth/HiBean host link.
    TransportKind kind() const override
    {
        return TransportKind::Bluetooth;
    }

    // Negotiated ATT MTU (falls back to the configured preferred MTU).
    virtual std::uint16_t mtu() const = 0;

    // Send one message, chunked to mtu - 3 bytes and notified on NUS TX.
    // Safe to call from any task; returns false when the peer is not ready.
    virtual bool notify(const std::uint8_t *data, std::size_t len) = 0;

    // ITc4Transport: BLE status lines are delivered as NUS notifications.
    bool send(const std::uint8_t *data, std::size_t len) override
    {
        return notify(data, len);
    }

    // BLE is the streaming transport (HiBean consumes pushed status lines).
    bool wants_unsolicited_status() const override
    {
        return true;
    }

    void set_listener(ITc4TransportListener *listener) override
    {
        listener_ = listener;
    }

  protected:
    ITc4TransportListener *listener_ = nullptr;
};

} // namespace cubean
