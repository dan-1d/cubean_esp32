/*
 * Transport abstraction for the TC4/HiBean bridge.
 *
 * The bridge that turns Cubean roaster metrics into TC4/HiBean ASCII does not
 * care whether the ASCII bytes travel over a BLE Nordic UART Service (HiBean)
 * or over a direct USB-Serial/JTAG pipe to a host computer (Artisan). Both
 * transports implement ITc4Transport and feed ITc4TransportListener, so the
 * same bridge code (cubean_tc4_bridge) serves both.
 *
 * The concrete transports live in
 * cubean_ble_stream and cubean_usb_serial_stream.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace cubean
{

enum class TransportKind
{
    Bluetooth,
    UsbSerial,
};

class ITc4Transport;

/*
 * Receives TC4/HiBean traffic from a transport. Callbacks run in the transport's
 * own dispatch task, so implementations may format strings but must not block.
 *
 * The source transport is passed so the bridge can tell a HiBean/BLE command
 * from an Artisan/USB command (the same bridge serves both).
 */
class ITc4TransportListener
{
  public:
    virtual ~ITc4TransportListener() = default;

    // A peer wrote `len` bytes of TC4/HiBean command data.
    virtual void on_command(ITc4Transport &source, const std::uint8_t *data, std::size_t len) = 0;

    virtual void on_connect(ITc4Transport &source) = 0;
    virtual void on_disconnect(ITc4Transport &source) = 0;

    // BLE-only: subscription state. Transports that cannot be "subscribed"
    // (USB-Serial) never call this; the default no-op keeps them simple.
    virtual void on_subscribe(bool subscribed)
    {
        (void)subscribed;
    }
};

/*
 * One bidirectional byte transport that the bridge writes status lines to and
 * receives commands from.
 */
class ITc4Transport
{
  public:
    virtual ~ITc4Transport() = default;

    // Which host link this transport represents.
    virtual TransportKind kind() const = 0;

    // True when a peer is connected and can receive data.
    virtual bool ready() const = 0;

    // Send one message (a complete TC4 status/channel line). Safe to call from
    // any task; returns false when the peer is not ready.
    virtual bool send(const std::uint8_t *data, std::size_t len) = 0;

    // True if this transport accepts unsolicited/streamed status lines in
    // addition to command replies. The BLE (HiBean) transport streams and
    // returns true; the direct USB-Serial (Artisan) link is strictly polled, so
    // it returns false and only ever gets a status line in reply to READ.
    virtual bool wants_unsolicited_status() const
    {
        return false;
    }

    // Register (or clear, with nullptr) the listener.
    virtual void set_listener(ITc4TransportListener *listener) = 0;
};

} // namespace cubean
