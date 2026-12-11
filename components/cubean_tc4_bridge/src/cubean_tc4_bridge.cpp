/*
 * TC4/HiBean bridge implementation.
 */
#include "cubean_tc4_bridge.hpp"

#include <string>

#include "cubean_status_indicator.hpp"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace cubean
{
namespace
{
const char *TAG = "cubean_tc4";

std::uint32_t now_ms()
{
    return static_cast<std::uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

std::uint8_t clamp_percent(double value)
{
    if (value <= 0.0)
    {
        return 0;
    }
    if (value >= static_cast<double>(HEAT_FAN_MAX))
    {
        return HEAT_FAN_MAX;
    }
    return static_cast<std::uint8_t>(value + 0.5);
}
} // namespace

Tc4Bridge::Tc4Bridge(CubeanUartInterface &uart, ITc4Transport &transport, const Tc4BridgeConfig &config)
    : uart_(uart), config_(config), handler_(config.curve)
{
    attach_transport(transport);
    commanded_ = config_.initial_command;
    unit_ = config_.unit;
}

void Tc4Bridge::attach_transport(ITc4Transport &transport)
{
    for (ITc4Transport *existing : transports_)
    {
        if (existing == &transport)
        {
            return;
        }
    }
    transports_.push_back(&transport);
    if (running_)
    {
        transport.set_listener(this);
    }
}

Tc4Bridge::~Tc4Bridge()
{
    stop();
}

bool Tc4Bridge::start()
{
    if (running_)
    {
        return true;
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        commanded_ = config_.initial_command;
        unit_ = config_.unit;
    }

    uart_.set_listener(this);
    for (ITc4Transport *transport : transports_)
    {
        transport->set_listener(this);
    }
    running_ = true;

    if (config_.stream_status && config_.stream_interval_ms > 0)
    {
        TaskHandle_t handle = nullptr;
        if (xTaskCreate(stream_task_entry, "cubean_tc4", 4096, this, 4, &handle) != pdPASS)
        {
            ESP_LOGE(TAG, "failed to create status stream task");
        }
        else
        {
            stream_task_ = handle;
        }
    }
    return true;
}

void Tc4Bridge::stop()
{
    running_ = false;
    if (stream_task_ != nullptr)
    {
        vTaskDelay(pdMS_TO_TICKS(20));
        vTaskDelete(reinterpret_cast<TaskHandle_t>(stream_task_));
        stream_task_ = nullptr;
    }
    for (ITc4Transport *transport : transports_)
    {
        transport->set_listener(nullptr);
    }
    uart_.set_listener(nullptr);
}

RoasterMetrics Tc4Bridge::latest_metrics() const
{
    std::lock_guard<std::mutex> lock(state_mutex_);
    return latest_;
}

RoasterCommand Tc4Bridge::snapshot_command() const
{
    std::lock_guard<std::mutex> lock(state_mutex_);
    return commanded_;
}

bool Tc4Bridge::snapshot_panel_command(RoasterCommand &out) const
{
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!have_panel_command_)
    {
        return false;
    }
    out = panel_command_;
    return true;
}

TemperatureUnit Tc4Bridge::snapshot_unit() const
{
    std::lock_guard<std::mutex> lock(state_mutex_);
    return unit_;
}

void Tc4Bridge::on_roaster_frame(const RoasterToControllerFrame &frame)
{
    const std::uint32_t now = now_ms();

    // Monitor-only: the factory panel's family nibble is authoritative while it
    // is fresh (reference firmware's 2 s PANEL_TTL_MS). Past the TTL decoding
    // falls back to the automatic selector, which resumes from the last value.
    bool panel_fresh = false;
    std::uint8_t panel_state = 0;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        panel_fresh = have_panel_state_ && (now - panel_state_ms_) <= config_.panel_ttl_ms;
        panel_state = panel_state_;
    }

    RoasterMetrics metrics;
    {
        std::lock_guard<std::mutex> lock(handler_mutex_);
        if (config_.use_panel_curve)
        {
            if (panel_fresh)
            {
                handler_.set_panel_family(classify_temperature_family(panel_state));
            }
            else
            {
                handler_.clear_panel_family();
            }
        }
        metrics = handler_.to_metrics(frame, now);
    }

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        latest_ = metrics;
        have_latest_ = true;
        latest_rx_ms_ = now;
    }
    if (status_indicator_ != nullptr)
    {
        status_indicator_->on_roaster_data();
    }
}

void Tc4Bridge::attach_pid(PidController *pid)
{
    pid_ = pid;
}

void Tc4Bridge::attach_status_indicator(IStatusIndicator *indicator)
{
    status_indicator_ = indicator;
}

bool Tc4Bridge::read_celsius(float &out)
{
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!have_latest_)
    {
        return false;
    }
    if ((now_ms() - latest_rx_ms_) > CUBEAN_PID_STALE_TIMEOUT_MS)
    {
        return false;
    }
    out = latest_.bean_temp_c;
    return true;
}

void Tc4Bridge::set_heat_percent(std::uint8_t percent)
{
    RoasterCommand command;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        commanded_.heat_percentage = percent;
        if (percent > 0)
        {
            commanded_.family_state.state = RoasterState::Active;
        }
        command = commanded_;
    }
    if (uart_.can_transmit())
    {
        uart_.send(MetricHandler::to_frame(command));
    }
    ESP_LOGD(TAG, "PID applied heat=%u %%", static_cast<unsigned>(percent));
}

std::uint8_t Tc4Bridge::heat_percent() const
{
    std::lock_guard<std::mutex> lock(state_mutex_);
    return commanded_.heat_percentage;
}

void Tc4Bridge::set_temperature_curve(TemperatureCurve curve)
{
    std::lock_guard<std::mutex> lock(handler_mutex_);
    handler_.set_temperature_curve(curve);
    ESP_LOGI(TAG, "temperature curve %s",
             curve == TemperatureCurve::High
                 ? "forced HIGH (upper range)"
                 : (curve == TemperatureCurve::Low ? "forced LOW (lower range)" : "automatic"));
}

TemperatureCurve Tc4Bridge::temperature_curve() const
{
    std::lock_guard<std::mutex> lock(handler_mutex_);
    return handler_.temperature_curve();
}

void Tc4Bridge::on_control_frame(const ControllerToRoasterFrame &frame)
{
    // Monitor-only tap of the factory panel's control frame. Cache it so the
    // status line can echo the panel's real heat/fan, and keep the drum/mode,
    // cooling state and filter for diagnostics. The ESP32's own commanded_ state
    // never reaches the roaster in monitor mode, so it is not the truth here.
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        panel_command_ = MetricHandler::to_command(frame);
        have_panel_command_ = true;
        // Keep the raw family high nibble: 0x60/0x70 are valid panel families
        // even though RoasterFamily only names 0x20/0x30.
        panel_state_ = static_cast<std::uint8_t>(frame.family);
        have_panel_state_ = true;
        panel_state_ms_ = now_ms();
    }
    ESP_LOGD(TAG, "panel>hw filter=%u heat=%u fan=%u mode=0x%02X family=0x%02X state=0x%X",
             static_cast<unsigned>(frame.filter), static_cast<unsigned>(frame.heat), static_cast<unsigned>(frame.fan),
             static_cast<unsigned>(frame.mode), static_cast<unsigned>(frame.family),
             static_cast<unsigned>(frame.state));
}

void Tc4Bridge::on_command(ITc4Transport &source, const std::uint8_t *data, std::size_t len)
{
    if (data == nullptr || len == 0)
    {
        return;
    }

    if (source.kind() == TransportKind::UsbSerial && status_indicator_ != nullptr)
    {
        status_indicator_->on_artisan_request();
    }

    const bool reply_to_artisan = source.kind() == TransportKind::UsbSerial;

    // HiBean/Artisan may pack several CR/LF-terminated lines into one write.
    std::size_t start = 0;
    for (std::size_t i = 0; i <= len; ++i)
    {
        if (i == len || data[i] == '\r' || data[i] == '\n')
        {
            if (i > start)
            {
                handle_line(std::string_view(reinterpret_cast<const char *>(data + start), i - start),
                            reply_to_artisan);
            }
            start = i + 1;
        }
    }
}

void Tc4Bridge::handle_line(std::string_view line, bool reply_to_artisan)
{
    const std::optional<Tc4Command> parsed = parse_command(line);
    if (!parsed.has_value())
    {
        ESP_LOGW(TAG, "unrecognised BLE command");
        return;
    }

    switch (parsed->type)
    {
    case Tc4CommandType::Read:
        publish_status(false, reply_to_artisan); // explicit reply to the poll
        return;

    case Tc4CommandType::Channel:
    {
        // Always answer the canonical mask (channel 1 = ET, channel 2 = BT).
        // The READ field layout is fixed, so echoing an arbitrary requested mask
        // (e.g. CHAN;1200) can only confuse the host's channel mapping.
        broadcast(format_channels(), false, reply_to_artisan);
        return;
    }

    case Tc4CommandType::Units:
    {
        TemperatureUnit unit = TemperatureUnit::Celsius;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            unit_ = parsed->unit_cf == 'F' ? TemperatureUnit::Fahrenheit : TemperatureUnit::Celsius;
            unit = unit_;
        }
        // Acknowledge so hosts (Artisan) do not wait for the serial timeout.
        broadcast(format_units(unit), false, reply_to_artisan);
        return;
    }

    case Tc4CommandType::FilterWeight:
        // Temperature-filter weights are acknowledged (not applied); see the codec.
        broadcast(format_filter_weight(static_cast<int>(parsed->value)), false, reply_to_artisan);
        return;

    case Tc4CommandType::PidEnable:
    case Tc4CommandType::PidDisable:
    case Tc4CommandType::PidSetpoint:
    case Tc4CommandType::PidKp:
    case Tc4CommandType::PidKi:
    case Tc4CommandType::PidKd:
    case Tc4CommandType::PidCombined:
        handle_pid_command(*parsed);
        return;

    default:
    {
        // Manual heat, cooling and shutdown take the heater away from the PID
        // (handleOT1()/handleCOOL()/shutdown()/eStop() in the reference).
        if (parsed->type == Tc4CommandType::HeaterOt1 || parsed->type == Tc4CommandType::Cool ||
            parsed->type == Tc4CommandType::Off || parsed->type == Tc4CommandType::EStop)
        {
            if (pid_ != nullptr)
            {
                pid_->set_mode(PidMode::Manual);
            }
        }

        const RoasterCommand current = snapshot_command();
        const std::optional<RoasterCommand> updated = to_roaster_command(*parsed, current);
        if (!updated.has_value())
        {
            return;
        }
        apply_command(*updated);
        return;
    }
    }
}

void Tc4Bridge::handle_pid_command(const Tc4Command &command)
{
    if (pid_ == nullptr)
    {
        ESP_LOGW(TAG, "PID command received but no PID controller is attached");
        return;
    }

    switch (command.type)
    {
    case Tc4CommandType::PidEnable:
        pid_->set_mode(PidMode::Automatic);
        ESP_LOGI(TAG, "PID enabled (setpoint %.1f C)", pid_->setpoint());
        return;

    case Tc4CommandType::PidDisable:
    {
        pid_->set_mode(PidMode::Manual);
        RoasterCommand updated;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            commanded_.heat_percentage = 0;
            updated = commanded_;
        }
        apply_command(updated);
        ESP_LOGI(TAG, "PID disabled, heater off");
        return;
    }

    case Tc4CommandType::PidSetpoint:
        if (!pid_->set_setpoint(command.value))
        {
            const PidConfig config = pid_->config();
            ESP_LOGW(TAG, "PID setpoint %.1f C rejected (valid range %.1f..%.1f C)", command.value, config.setpoint_min,
                     config.setpoint_max);
            return;
        }
        ESP_LOGI(TAG, "PID setpoint %.1f C", pid_->setpoint());
        return;

    case Tc4CommandType::PidKp:
    case Tc4CommandType::PidKi:
    case Tc4CommandType::PidKd:
    {
        const PidConfig config = pid_->config();
        const double kp = (command.type == Tc4CommandType::PidKp) ? command.value : config.kp;
        const double ki = (command.type == Tc4CommandType::PidKi) ? command.value : config.ki;
        const double kd = (command.type == Tc4CommandType::PidKd) ? command.value : config.kd;
        pid_->set_tunings(kp, ki, kd);
        const PidConfig applied = pid_->config();
        ESP_LOGI(TAG, "PID tunings Kp=%.2f Ki=%.2f Kd=%.2f", applied.kp, applied.ki, applied.kd);
        return;
    }

    case Tc4CommandType::PidCombined:
    {
        // Artisan "PID:<heat>;<fan>;<setpoint>": apply heat and fan manually and
        // store the setpoint, like applyArtisanPID() in the reference server.
        const double setpoint = command.value3;
        if (!pid_->set_setpoint(setpoint))
        {
            const PidConfig config = pid_->config();
            ESP_LOGW(TAG, "Artisan PID setpoint %.1f C rejected (valid range %.1f..%.1f C)", setpoint,
                     config.setpoint_min, config.setpoint_max);
        }

        RoasterCommand updated = snapshot_command();
        updated.heat_percentage = clamp_percent(command.value);
        updated.fan_speed_percentage = clamp_percent(command.value2);
        if (updated.heat_percentage > 0 || updated.fan_speed_percentage > 0)
        {
            updated.family_state.state = RoasterState::Active;
        }
        apply_command(updated);
        ESP_LOGI(TAG, "Artisan PID line: heat=%u %% fan=%u %% setpoint=%.1f C",
                 static_cast<unsigned>(updated.heat_percentage), static_cast<unsigned>(updated.fan_speed_percentage),
                 pid_->setpoint());
        return;
    }

    default:
        return;
    }
}

void Tc4Bridge::apply_command(const RoasterCommand &command)
{
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        commanded_ = command;
    }
    if (uart_.can_transmit())
    {
        uart_.send(MetricHandler::to_frame(command));
    }
}

void Tc4Bridge::publish_status(bool unsolicited, bool reply_to_artisan)
{
    const RoasterMetrics metrics = latest_metrics();
    RoasterCommand commanded = snapshot_command();

    // Monitor-only mode: the factory panel owns the roaster, so echo the panel's
    // latest heat/fan instead of this controller's own command state (which never
    // reaches the roaster on the RX-only link). Falls back to commanded_ until the
    // first panel frame arrives or when not monitoring the panel.
    RoasterCommand panel;
    if (uart_.monitoring_panel() && snapshot_panel_command(panel))
    {
        commanded = panel;
    }

    const TemperatureUnit unit = snapshot_unit();
    broadcast(format_status(metrics, commanded, unit), unsolicited, reply_to_artisan);
}

void Tc4Bridge::broadcast(const std::string &line, bool unsolicited, bool reply_to_artisan)
{
    if (line.empty())
    {
        return;
    }
    bool sent_to_artisan = false;
    for (ITc4Transport *transport : transports_)
    {
        if (!transport->ready())
        {
            continue;
        }
        // Streamed status goes only to transports that opt in (BLE/HiBean).
        // The polled USB-Serial (Artisan) link gets a line only in reply to a
        // command, so it never receives unsolicited sample data.
        if (unsolicited && !transport->wants_unsolicited_status())
        {
            continue;
        }
        if (transport->send(reinterpret_cast<const std::uint8_t *>(line.data()), line.size()) &&
            transport->kind() == TransportKind::UsbSerial)
        {
            sent_to_artisan = true;
        }
    }

    if (reply_to_artisan && sent_to_artisan && status_indicator_ != nullptr)
    {
        status_indicator_->on_artisan_response();
    }
}

bool Tc4Bridge::any_transport_ready() const
{
    for (ITc4Transport *transport : transports_)
    {
        if (transport->ready())
        {
            return true;
        }
    }
    return false;
}

void Tc4Bridge::on_subscribe(bool subscribed)
{
    ESP_LOGI(TAG, "HiBean %s", subscribed ? "subscribed" : "unsubscribed");
    if (subscribed)
    {
        publish_status(true); // BLE stream push (unsolicited)
    }
}

void Tc4Bridge::on_connect(ITc4Transport &source)
{
    ESP_LOGI(TAG, "%s client connected", source.kind() == TransportKind::Bluetooth ? "HiBean (BLE)" : "Artisan (USB)");
    if (source.kind() == TransportKind::Bluetooth && status_indicator_ != nullptr)
    {
        status_indicator_->on_bluetooth_connected(true);
    }
}

void Tc4Bridge::on_disconnect(ITc4Transport &source)
{
    ESP_LOGI(TAG, "%s client disconnected",
             source.kind() == TransportKind::Bluetooth ? "HiBean (BLE)" : "Artisan (USB)");
    if (source.kind() == TransportKind::Bluetooth && status_indicator_ != nullptr)
    {
        status_indicator_->on_bluetooth_connected(false);
    }
}

void Tc4Bridge::stream_task_entry(void *arg)
{
    static_cast<Tc4Bridge *>(arg)->stream_loop();
}

void Tc4Bridge::stream_loop()
{
    while (running_)
    {
        vTaskDelay(pdMS_TO_TICKS(config_.stream_interval_ms));
        if (running_ && any_transport_ready())
        {
            publish_status(true); // periodic stream, BLE only
        }
    }
    vTaskDelete(nullptr);
}

} // namespace cubean
