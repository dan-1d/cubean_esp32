/*
 * TC4/HiBean bridge.
 *
 * Wires the three pieces together:
 *   - cubean_uart_interface  : roaster RX/TX frames
 *   - cubean_metric_handler  : frame <-> engineering units
 *   - cubean_tc4_hibean      : engineering units <-> TC4/HiBean ASCII
 *   - cubean_ble_stream      : Nordic UART Service transport
 *
 * Received roaster frames are decoded once and cached; a HiBean READ (polled
 * mode) or a periodic timer (stream mode) renders the TC4 status line and pushes
 * it over NUS TX. Inbound NUS RX commands are parsed and forwarded to the
 * roaster as control frames.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>

#include "cubean_ble_stream.hpp"
#include "cubean_metric_handler.hpp"
#include "cubean_pid.hpp"
#include "cubean_uart_interface.hpp"
#include "tc4_hibean_protocol.hpp"

namespace cubean
{

struct HibeanBridgeConfig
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
    RoasterCommand initial_command{};
};

class HibeanBridge : public IFrameListener, public IBleEventListener, public ITemperatureSource, public IHeatSink
{
  public:
    HibeanBridge(CubeanUartInterface &uart, BleStream &ble, const HibeanBridgeConfig &config);
    ~HibeanBridge() override;

    // Register listeners (must be called before uart.start()/ble.start()) and
    // start the optional status stream task.
    bool start();
    void stop();

    // Attach (or detach, with nullptr) the PID controller that handles the
    // PID commands. Without one the commands are logged and ignored.
    void attach_pid(PidController *pid);

    // IFrameListener (UART RX task): decode and cache the latest reading.
    void on_roaster_frame(const RoasterToControllerFrame &frame) override;
    void on_control_frame(const ControllerToRoasterFrame &frame) override;

    // IBleEventListener (BLE dispatch task): parse and apply HiBean commands.
    void on_command(const std::uint8_t *data, std::size_t len) override;
    void on_subscribe(bool subscribed) override;
    void on_connect() override;
    void on_disconnect() override;

    // ITemperatureSource: latest bean temperature, or false when it is stale.
    bool read_celsius(float &out) override;

    // IHeatSink: heater output from the PID loop.
    void set_heat_percent(std::uint8_t percent) override;
    std::uint8_t heat_percent() const override;

  private:
    void handle_line(std::string_view line);
    void handle_pid_command(const Tc4Command &command);
    void apply_command(const RoasterCommand &command);
    void publish_status();

    RoasterMetrics latest_metrics() const;
    RoasterCommand snapshot_command() const;
    TemperatureUnit snapshot_unit() const;

    static void stream_task_entry(void *arg);
    void stream_loop();

    CubeanUartInterface &uart_;
    BleStream &ble_;
    HibeanBridgeConfig config_;
    MetricHandler handler_;
    PidController *pid_ = nullptr;

    mutable std::mutex state_mutex_;
    RoasterMetrics latest_{};
    bool have_latest_ = false;
    std::uint32_t latest_rx_ms_ = 0;
    RoasterCommand commanded_{};
    TemperatureUnit unit_ = TemperatureUnit::Celsius;

    volatile bool running_ = false;
    void *stream_task_ = nullptr;
};

} // namespace cubean
