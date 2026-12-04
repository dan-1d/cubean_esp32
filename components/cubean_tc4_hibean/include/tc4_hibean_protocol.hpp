/*
 * TC4/HiBean ASCII protocol codec.
 *
 * HiBean (and Artisan in TC4 mode) talk to the roaster over a Nordic UART
 * Service using a small line-oriented ASCII dialect. The reference firmware
 * (SkywalkerRoasterLab/Cubean/src/main.cpp, handleREAD()/handleCHAN() and
 * parseAndExecuteCommands()) is the authoritative source for the exact strings.
 *
 * This component is pure C++ (no ESP-IDF headers) so it can be unit-tested on
 * the host. It converts between the engineering-unit structs of
 * cubean_metric_handler and the TC4/HiBean wire format:
 *
 *   status   : "0,<bean>,<env>,<burner>,<fan>\r\n"
 *   channels : "# Active channels set to 2100\r\n"
 *   commands : READ, CHAN, OT1;<h>, OT2;<f>, DRUM;<x>, FILTER;<x>,
 *              COOL;<x>, OFF, ESTOP, UNITS;<C|F>, PID:... and PID;<...>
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
 * Render one TC4/HiBean status line. `metrics` supplies the decoded bean
 * temperature; `commanded` supplies the heat/fan echo. The reference firmware
 * reports the same decoded temperature for both BT and ET and echoes its own
 * commanded heat/fan values (handleREAD()).
 */
std::string format_status(const RoasterMetrics &metrics, const RoasterCommand &commanded,
                          TemperatureUnit unit = TemperatureUnit::Celsius);

// TC4 channel handshake: "# Active channels set to 2100\r\n".
std::string format_channels();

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
