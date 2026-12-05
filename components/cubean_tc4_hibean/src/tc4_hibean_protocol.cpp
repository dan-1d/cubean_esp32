/*
 * TC4/HiBean ASCII protocol codec implementation.
 *
 * Strings and command grammar follow the TC4 channel convention used by both
 * HiBean and Artisan's ARDUINOTC4 meter:
 *   - handleREAD()  -> "0,<ET>,<BT>,<heat>,<fan>\r\n"  (comma field 1 = ET,
 *                      field 2 = BT; this roaster has no ET probe, so ET is the
 *                      -1.0 "probe invalid" sentinel)
 *   - handleCHAN()  -> "# Active channels set to 2100\r\n"
 *   - parseAndExecuteCommands() -> OT1/OT2/DRUM/FILTER/FILT/COOL/OFF/ESTOP/PID/UNITS
 *
 * Drum and cooling are command-only on the wire; HiBean reports them over a
 * separate JSON/WebSocket API, not on the READ status line.
 */
#include "tc4_hibean_protocol.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace cubean
{
namespace
{

std::string trim(std::string_view in)
{
    std::size_t begin = 0;
    std::size_t end = in.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(in[begin])) != 0)
    {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(in[end - 1])) != 0)
    {
        --end;
    }
    return std::string(in.substr(begin, end - begin));
}

std::string to_upper(std::string value)
{
    for (char &c : value)
    {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return value;
}

std::vector<std::string> split(const std::string &value, char delimiter)
{
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true)
    {
        const std::size_t pos = value.find(delimiter, start);
        if (pos == std::string::npos)
        {
            parts.push_back(value.substr(start));
            break;
        }
        parts.push_back(value.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

double to_double(const std::string &value)
{
    return std::strtod(value.c_str(), nullptr);
}

std::uint8_t clamp_percent(double value)
{
    if (value <= 0.0)
    {
        return 0;
    }
    if (value >= 100.0)
    {
        return HEAT_FAN_MAX;
    }
    return static_cast<std::uint8_t>(value + 0.5);
}

std::uint8_t clamp_filter(double value)
{
    if (value < static_cast<double>(FILTER_MIN))
    {
        return FILTER_MIN;
    }
    if (value > static_cast<double>(FILTER_MAX))
    {
        return FILTER_MAX;
    }
    return static_cast<std::uint8_t>(value + 0.5);
}

} // namespace

std::string format_channels(std::string_view mask)
{
    if (mask.empty())
    {
        mask = "2100";
    }
    return std::string("# Active channels set to ") + std::string(mask) + "\r\n";
}

std::string format_filter_weight(int weight)
{
    char buffer[64];
    const int written = std::snprintf(buffer, sizeof(buffer), "# Physical channel 1 filter set to %d\r\n", weight);
    if (written <= 0)
    {
        return std::string();
    }
    return std::string(buffer, static_cast<std::size_t>(written));
}

std::string format_units(TemperatureUnit unit)
{
    return unit == TemperatureUnit::Fahrenheit ? "# Units set to F\r\n" : "# Units set to C\r\n";
}

std::string format_status(const RoasterMetrics &metrics, const RoasterCommand &commanded, TemperatureUnit unit)
{
    float temperature = metrics.bean_temp_c;
    if (unit == TemperatureUnit::Fahrenheit)
    {
        temperature = temperature * 1.8f + 32.0f;
    }

    // "0,<ET>,<BT>,<heat>,<fan>\r\n" with one decimal place. TC4 channel 1 is ET
    // (second comma field) and channel 2 is BT (third); both HiBean's TC4-compatible
    // device entries and Artisan's ARDUINOTC4 meter read that layout. This roaster
    // has a single (bean) probe, so the ET slot carries the -1.0 "probe invalid"
    // sentinel (cyrusct82/OpenSki convention) and is not unit-converted.
    char buffer[96];
    const int written = std::snprintf(buffer, sizeof(buffer), "0,-1.0,%.1f,%u,%u\r\n", static_cast<double>(temperature),
                                      static_cast<unsigned>(commanded.heat_percentage),
                                      static_cast<unsigned>(commanded.fan_speed_percentage));
    if (written <= 0)
    {
        return std::string();
    }
    return std::string(buffer, static_cast<std::size_t>(written));
}

std::optional<Tc4Command> parse_command(std::string_view line)
{
    std::string text = to_upper(trim(line));
    if (text.empty())
    {
        return std::nullopt;
    }

    // Combined Artisan PID line: "PID:<heat>;<fan>;<setpoint>".
    if (text.rfind("PID:", 0) == 0)
    {
        const std::vector<std::string> parts = split(text.substr(4), ';');
        Tc4Command command;
        command.type = Tc4CommandType::PidCombined;
        if (parts.size() > 0)
        {
            command.value = to_double(parts[0]);
        }
        if (parts.size() > 1)
        {
            command.value2 = to_double(parts[1]);
        }
        if (parts.size() > 2)
        {
            command.value3 = to_double(parts[2]);
        }
        return command;
    }

    const std::vector<std::string> parts = split(text, ';');
    const std::string &name = parts[0];
    std::string sub;
    std::string param;
    if (parts.size() == 2)
    {
        param = parts[1];
    }
    else if (parts.size() >= 3)
    {
        sub = parts[1];
        param = parts[2];
    }

    Tc4Command command;

    if (name == "READ")
    {
        command.type = Tc4CommandType::Read;
        return command;
    }
    if (name == "CHAN")
    {
        command.type = Tc4CommandType::Channel;
        command.param_text = param; // requested channel mask, e.g. "1200" (not echoed)
        return command;
    }
    if (name == "UNITS")
    {
        command.type = Tc4CommandType::Units;
        command.unit_cf = param.empty() ? 'C' : param[0];
        return command;
    }
    if (name == "OT1")
    {
        command.type = Tc4CommandType::HeaterOt1;
        command.value = to_double(param);
        return command;
    }
    if (name == "OT2")
    {
        command.type = Tc4CommandType::FanOt2;
        command.value = to_double(param);
        return command;
    }
    if (name == "DRUM")
    {
        command.type = Tc4CommandType::Drum;
        command.value = to_double(param);
        return command;
    }
    if (name == "FILTER")
    {
        command.type = Tc4CommandType::Filter;
        command.value = to_double(param);
        return command;
    }
    if (name == "FILT")
    {
        // Temperature-filter weight (reference CMD_FILTER_WEIGHT). Only the first
        // value of "FILT;70,70,70,70" is parsed; it is acknowledged, not applied.
        command.type = Tc4CommandType::FilterWeight;
        command.value = to_double(param);
        return command;
    }
    if (name == "COOL")
    {
        command.type = Tc4CommandType::Cool;
        command.value = to_double(param);
        return command;
    }
    if (name == "OFF")
    {
        command.type = Tc4CommandType::Off;
        return command;
    }
    if (name == "ESTOP")
    {
        command.type = Tc4CommandType::EStop;
        return command;
    }
    if (name == "PID")
    {
        if (param == "ON")
        {
            command.type = Tc4CommandType::PidEnable;
            return command;
        }
        if (param == "OFF")
        {
            command.type = Tc4CommandType::PidDisable;
            return command;
        }
        if (sub == "SV")
        {
            command.type = Tc4CommandType::PidSetpoint;
            command.value = to_double(param);
            return command;
        }
        if (sub == "KP")
        {
            command.type = Tc4CommandType::PidKp;
            command.value = to_double(param);
            return command;
        }
        if (sub == "KI")
        {
            command.type = Tc4CommandType::PidKi;
            command.value = to_double(param);
            return command;
        }
        if (sub == "KD")
        {
            command.type = Tc4CommandType::PidKd;
            command.value = to_double(param);
            return command;
        }
        return std::nullopt; // PM and other PID subcommands are not handled.
    }

    return std::nullopt;
}

std::optional<RoasterCommand> to_roaster_command(const Tc4Command &command, const RoasterCommand &current)
{
    RoasterCommand mapped = current;

    switch (command.type)
    {
    case Tc4CommandType::HeaterOt1:
        mapped.heat_percentage = clamp_percent(command.value);
        if (mapped.heat_percentage > 0 && mapped.family_state.state == RoasterState::Idle)
        {
            mapped.family_state.state = RoasterState::Active;
        }
        return mapped;

    case Tc4CommandType::FanOt2:
        mapped.fan_speed_percentage = clamp_percent(command.value);
        if (mapped.fan_speed_percentage > 0 && mapped.family_state.state == RoasterState::Idle)
        {
            mapped.family_state.state = RoasterState::Active;
        }
        return mapped;

    case Tc4CommandType::Drum:
        mapped.mode = command.value > 0.0 ? 0x02 : 0x00;
        return mapped;

    case Tc4CommandType::Filter:
        mapped.filter = clamp_filter(command.value);
        return mapped;

    case Tc4CommandType::Cool:
        if (command.value > 0.0)
        {
            mapped.heat_percentage = 0;
            mapped.fan_speed_percentage = clamp_percent(command.value);
            mapped.family_state.state = RoasterState::BeanCoolingHighTemp;
        }
        else
        {
            mapped.fan_speed_percentage = 0;
            mapped.family_state.state = RoasterState::Idle;
        }
        return mapped;

    case Tc4CommandType::Off:
        mapped.heat_percentage = 0;
        mapped.fan_speed_percentage = 0;
        mapped.mode = 0x00;
        mapped.family_state.state = RoasterState::Idle;
        return mapped;

    case Tc4CommandType::EStop:
        mapped.heat_percentage = 0;
        mapped.fan_speed_percentage = HEAT_FAN_MAX;
        mapped.family_state.state = RoasterState::BeanCoolingHighTemp;
        return mapped;

    case Tc4CommandType::Read:
    case Tc4CommandType::Channel:
    case Tc4CommandType::Units:
    case Tc4CommandType::FilterWeight:
    case Tc4CommandType::PidEnable:
    case Tc4CommandType::PidDisable:
    case Tc4CommandType::PidSetpoint:
    case Tc4CommandType::PidKp:
    case Tc4CommandType::PidKi:
    case Tc4CommandType::PidKd:
    case Tc4CommandType::PidCombined:
    default:
        return std::nullopt;
    }
}

} // namespace cubean
