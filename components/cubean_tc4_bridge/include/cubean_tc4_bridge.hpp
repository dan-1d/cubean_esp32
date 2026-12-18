/*
 * TC4 bridge (shared by HiBean over BLE and Artisan over USB-Serial).
 *
 * Wires the three pieces together:
 *   - cubean_uart_interface  : roaster RX/TX frames
 *   - cubean_metric_handler  : frame <-> engineering units
 *   - cubean_tc4_protocol      : engineering units <-> TC4/HiBean ASCII
 *   - an ITc4Transport        : Nordic UART Service (cubean_ble_stream) or
 *                               direct USB-Serial/JTAG (cubean_usb_serial_stream)
 *
 * Received roaster frames are decoded once and cached; a HiBean/Artisan READ
 * (polled mode) or a periodic timer (stream mode) renders the TC4 status line
 * and pushes it over the transport. Inbound commands are parsed and forwarded to
 * the roaster as control frames.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "cubean_ble_stream.hpp"
#include "cubean_metric_handler.hpp"
#include "cubean_pid.hpp"
#include "cubean_uart_interface.hpp"
#include "tc4_protocol.hpp"
#include "tc4_transport.hpp"

namespace cubean
{

class IStatusIndicator;

struct Tc4BridgeConfig
{
    // false: strictly polled (HiBean writes READ). true: also push every
    // stream_interval_ms (the reference firmware's telemetry cadence).
    bool stream_status = false;
    std::uint32_t stream_interval_ms = 200;
    TemperatureUnit unit = TemperatureUnit::Celsius;
    // Temperature family curve used to decode the raw reading. Auto (default)
    // matches the reference firmware; the dummy BLE source forces High so its
    // synthetic raw ramp decodes to a smooth bean-temperature profile.
    TemperatureCurve curve = TemperatureCurve::Auto;
    // Monitor-only: use the factory panel's family nibble while it is fresh
    // (reference firmware behaviour). The 2 s TTL covers a missing panel.
    bool use_panel_curve = true;
    std::uint32_t panel_ttl_ms = 2000;
    RoasterCommand initial_command{};
};

class Tc4Bridge : public IFrameListener,
                  public IBleEventListener,
                  public ITemperatureSource,
                  public IHeatSink,
                  public ITemperatureCurveSink
{
  public:
    Tc4Bridge(CubeanUartInterface &uart, ITc4Transport &transport, const Tc4BridgeConfig &config);
    ~Tc4Bridge() override;

    // Register listeners (must be called before uart.start() and any transport
    // start()) and start the optional status stream task.
    bool start();
    void stop();

    // Attach (or detach, with nullptr) the PID controller that handles the
    // PID commands. Without one the commands are logged and ignored.
    void attach_pid(PidController *pid);

    // Attach (or detach, with nullptr) the status LED indicator. The bridge
    // reports roaster data, BLE connection state, and Artisan request/response
    // activity; the LED implementation decides how to render it.
    void attach_status_indicator(IStatusIndicator *indicator);

    // Add a second (or third) transport that this bridge also serves. Call
    // before start() to serve BLE and direct USB-Serial at the same time: one
    // bridge, one roaster link, both transports get the same data.
    void attach_transport(ITc4Transport &transport);

    // IFrameListener (UART RX task): decode and cache the latest reading.
    void on_roaster_frame(const RoasterToControllerFrame &frame) override;
    void on_control_frame(const ControllerToRoasterFrame &frame) override;

    // ITc4TransportListener (transport dispatch task): parse/apply TC4 commands.
    void on_command(ITc4Transport &source, const std::uint8_t *data, std::size_t len) override;
    void on_subscribe(bool subscribed) override;
    void on_connect(ITc4Transport &source) override;
    void on_disconnect(ITc4Transport &source) override;

    // ITemperatureSource: latest bean temperature, or false when it is stale.
    bool read_celsius(float &out) override;

    // IHeatSink: heater output from the PID loop.
    void set_heat_percent(std::uint8_t percent) override;
    std::uint8_t heat_percent() const override;

    // ITemperatureCurveSink: force the LOW/HIGH decode curve (Auto = automatic).
    // Called from the curve-button task while roaster frames are decoded on the
    // UART RX task, so the handler is mutex-protected.
    void set_temperature_curve(TemperatureCurve curve) override;
    TemperatureCurve temperature_curve() const;

  private:
    void handle_line(std::string_view line, bool reply_to_artisan);
    void handle_pid_command(const Tc4Command &command);
    void apply_command(const RoasterCommand &command);
    // unsolicited=false: reply to a READ (all ready transports).
    // unsolicited=true: streamed push (only transports that opt in, i.e. BLE).
    // reply_to_artisan marks the line as a response to an Artisan request, which
    // is what the status LED uses for its white flash.
    void publish_status(bool unsolicited = false, bool reply_to_artisan = false);

    // Send one rendered line to the transports that should receive it.
    void broadcast(const std::string &line, bool unsolicited = false, bool reply_to_artisan = false);
    bool any_transport_ready() const;

    RoasterMetrics latest_metrics() const;
    RoasterCommand snapshot_command() const;
    // Monitor-only: copy the latest factory-panel command; false if none seen.
    bool snapshot_panel_command(RoasterCommand &out) const;
    TemperatureUnit snapshot_unit() const;

    static void stream_task_entry(void *arg);
    void stream_loop();

    CubeanUartInterface &uart_;
    std::vector<ITc4Transport *> transports_;
    Tc4BridgeConfig config_;
    MetricHandler handler_;
    // Guards handler_ (decoding on the UART RX task vs. curve overrides from
    // the button task).
    mutable std::mutex handler_mutex_;
    PidController *pid_ = nullptr;
    IStatusIndicator *status_indicator_ = nullptr;

    mutable std::mutex state_mutex_;
    RoasterMetrics latest_{};
    bool have_latest_ = false;
    std::uint32_t latest_rx_ms_ = 0;
    RoasterCommand commanded_{};
    // Monitor-only: latest control frame tapped from the factory panel line. The
    // status line echoes its heat/fan; drum/mode, cooling state and filter are
    // retained here for diagnostics (the TC4 READ line has no fields for them).
    RoasterCommand panel_command_{};
    bool have_panel_command_ = false;
    // Panel family byte (frame[7] high nibble) and its freshness clock.
    std::uint8_t panel_state_ = 0;
    bool have_panel_state_ = false;
    std::uint32_t panel_state_ms_ = 0;
    TemperatureUnit unit_ = TemperatureUnit::Celsius;

    volatile bool running_ = false;
    void *stream_task_ = nullptr;
};

} // namespace cubean
