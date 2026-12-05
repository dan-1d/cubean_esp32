/*
 * TC4/HiBean ASCII protocol codec.
 *
 * HiBean (and Artisan in TC4 mode) talk to the roaster over a Nordic UART
 * Service using a small line-oriented ASCII dialect. The field order follows the
 * TC4 channel convention that both hosts apply to the READ reply:
 *
 *   status   : "0,<ET>,<BT>,<heat>,<fan>\r\n"   (ET is -1.0: no ET probe)
 *   channels : "# Active channels set to 2100\r\n"  (channel 1 = ET, 2 = BT)
 *   commands : READ, CHAN, OT1;<h>, OT2;<f>, DRUM;<x>, FILTER;<x>, FILT;<w>,
 *              COOL;<x>, OFF, ESTOP, UNITS;<C|F>, PID:... and PID;<...>
 *
 * The temperature is the third comma field (TC4 channel 2 = BT); the second
 * field is ET (channel 1). Putting BT in the second field makes HiBean show the
 * bean temperature as ET and 0 as BT. Artisan parses the same positions
 * (res[1] = ET, res[2] = BT) with its default ET Channel = 1 / BT Channel = 2.
 * Drum and cooling are not carried on the status line; HiBean reports them over
 * a separate JSON/WebSocket status API.
 */
#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "cubean_metrics.hpp"

namespace cubean
{

// Temperature unit used when rendering the TC4 status line.
enum class TemperatureUnit
{
    Celsius,
    Fahrenheit,
};

/*
 * Render one TC4/HiBean status line: "0,<ET>,<BT>,<heat>,<fan>\r\n". `metrics`
 * supplies the decoded bean temperature (BT, the third comma field - TC4
 * channel 2); `commanded` supplies the heat/fan echo. The ET field (second,
 * channel 1) is always -1.0 because this roaster has no ET probe and the
 * sentinel is not unit-converted. BT uses one decimal place and follows the
 * selected unit. HiBean and Artisan (ARDUINOTC4 with its default ET Channel 1 /
 * BT Channel 2) both read this layout unchanged.
 */
std::string format_status(const RoasterMetrics &metrics, const RoasterCommand &commanded,
                          TemperatureUnit unit = TemperatureUnit::Celsius);

// TC4 channel handshake: "# Active channels set to <mask>\r\n". `mask` defaults
// to "2100" (channel 1 = ET, channel 2 = BT). The bridge always replies with
// this fixed mask: the READ field layout is fixed, so echoing an arbitrary
// requested mask only risks confusing the host's channel mapping.
std::string format_channels(std::string_view mask = "2100");

// Reply to FILT;<w> (the reference's temperature-filter weights). The weight is
// acknowledged but not applied: "# Physical channel 1 filter set to <w>\r\n".
std::string format_filter_weight(int weight);

// Reply to UNITS;<C|F>: "# Units set to <C|F>\r\n".
std::string format_units(TemperatureUnit unit);

// Inbound command kinds, mirroring parseAndExecuteCommands() in the reference.
enum class Tc4CommandType
{
    Read,
    Channel,
    Units,
    HeaterOt1,
    FanOt2,
    Drum,
    Filter,
    FilterWeight,
    Cool,
    Off,
    EStop,
    PidEnable,
    PidDisable,
    PidSetpoint,
    PidKp,
    PidKi,
    PidKd,
    PidCombined,
};

struct Tc4Command
{
    Tc4CommandType type = Tc4CommandType::Read;
    double value = 0.0;  // primary operand (OT1/OT2/DRUM/FILTER/COOL/SV/KP/KI/KD)
    double value2 = 0.0; // PID combined: fan (OT2) operand
    double value3 = 0.0; // PID combined: setpoint operand
    char unit_cf = 'C';  // UNITS operand ('C' or 'F')
    std::string param_text; // raw operand text (CHAN mask, FILT weights, ...)
};

/*
 * Parse one ASCII command line. Leading/trailing whitespace and CR/LF are
 * ignored and the command is case-insensitive (the reference upper-cases its
 * input). Returns std::nullopt for unrecognised input.
 */
std::optional<Tc4Command> parse_command(std::string_view line);

/*
 * Map a parsed command onto the engineering command the UART layer sends.
 * Returns std::nullopt for read-only / handshake / unit / PID commands that do
 * not produce a control frame (the bridge handles those separately).
 */
std::optional<RoasterCommand> to_roaster_command(const Tc4Command &command, const RoasterCommand &current);

} // namespace cubean
