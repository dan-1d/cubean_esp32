/*
 * TC4/HiBean ASCII protocol codec.
 *
 * HiBean (and Artisan in TC4 mode) talk to the roaster over a Nordic UART
 * Service using a small line-oriented ASCII dialect. The reference firmware
 * (SkywalkerRoasterLab/Cubean/src/main.cpp, handleREAD()/handleCHAN() and
 * parseAndExecuteCommands()) is the authoritative source for the exact strings.
 *
 * It converts between the engineering-unit structs of
 * cubean_metric_handler and the TC4/HiBean wire format:
 *
 *   status   : "0,<bean>,0,<burner>,<fan>\r\n"   (ET field is 0: no ET sensor)
 *   channels : "# Active channels set to <mask>\r\n"
 *   commands : READ, CHAN, OT1;<h>, OT2;<f>, DRUM;<x>, FILTER;<x>, FILT;<w>,
 *              COOL;<x>, OFF, ESTOP, UNITS;<C|F>, PID:... and PID;<...>
 *
 * The 5-field status line matches the HiBean v1.63 reference handleREAD(); some
 * variants (e.g. SkyCommand.ino) append a 6th trailing field and use a different
 * channel mask ("# Active channels set to 0200"). Drum and cooling are not
 * carried on the status line in either reference - the HiBean firmware reports
 * them over a separate JSON/WebSocket status API.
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
 * Render one TC4/HiBean status line: "0,<BT>,0,<heat>,<fan>\r\n". `metrics`
 * supplies the decoded bean temperature (BT, second field, which HiBean reads);
 * `commanded` supplies the heat/fan echo. The ET field (third) is 0 because this
 * roaster has no ET sensor. BT uses one decimal place and follows the selected
 * unit (handleREAD()). Artisan's ARDUINOTC4 meter reads BT from the third field,
 * so it needs swapETBT=true to pick BT from the second field (see the USB docs).
 */
std::string format_status(const RoasterMetrics &metrics, const RoasterCommand &commanded,
                          TemperatureUnit unit = TemperatureUnit::Celsius);

// TC4 channel handshake: "# Active channels set to <mask>\r\n". `mask` defaults
// to "2100"; the bridge echoes the mask requested by an inbound CHAN command.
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
