/*
 * Deterministic mock roaster and panel profile.
 *
 * The mock transport uses this engine to synthesise both directions of the
 * Cubean link without any hardware:
 *
 *   - roaster -> controller status frames (temperature),
 *   - controller -> roaster panel frames (heat/fan/mode/family|state).
 *
 * The temperature is encoded with the same LOW/HIGH ADC curves that
 * cubean_metric_handler decodes, using the family nibble the mock panel
 * advertises. The raw code therefore jumps at the ~80 C hand-off exactly like
 * the real roaster, while the decoded temperature stays continuous.
 *
 * The engine is deliberately free of FreeRTOS and ESP-IDF so it can be reused
 * by the host validation test (`make test-mock-roaster`).
 */
#pragma once

#include <cstdint>

#include "cubean_protocol.hpp"

namespace cubean
{

// Predefined profiles for the mock roaster/panel source.
enum class MockScenario : std::uint8_t
{
    NormalPreheat, // 16 C -> 180 C, LOW range then HIGH range
    HotStart,      // 90 C -> 180 C, HIGH range throughout
    Drop,          // 190 C -> 60 C, HIGH range cooling into LOW
    HotCharge,     // 180 C -> 70 C (drop) -> 150 C (reheat)
    FullRoast,     // time-keyframed 140 s roast (temperature/heat/fan)
    LegacyRamp,    // 80 C -> 260 C ping-pong (previous dummy-BLE behaviour)
};

struct MockProfileConfig
{
    MockScenario scenario = MockScenario::FullRoast;

    // Maximum temperature change per second for the ramp scenarios. At the
    // default 200 ms frame cadence 5 C/s gives <= 1 C per sample. The FullRoast
    // scenario ignores this and follows its keyframe timeline exactly.
    float rate_c_per_s = 5.0f;

    // Scenario overrides for the ramp scenarios. 0 means "use the scenario
    // default". FullRoast uses its fixed keyframe schedule instead.
    float start_c = 0.0f;
    float target_c = 0.0f;

    // Restart the profile (NormalPreheat/HotStart/Drop) or reverse direction
    // (LegacyRamp) after reaching the target. Disabled by default so the
    // published temperature stays continuous at all times and simply holds at
    // the target.
    bool loop = false;
};

// One generated simulation step. temperature_raw is already encoded for the
// family in `family`; the panel frame should advertise that same family.
struct MockSample
{
    float temperature_c = 0.0f;
    RoasterFamily family = RoasterFamily::Low;
    RoasterState state = RoasterState::Active;
    std::uint8_t mode = 0x02;
    std::uint8_t heat = 0;
    std::uint8_t fan = 0;
    std::uint16_t temperature_raw = 0;
};

class MockRoasterProfile
{
  public:
    MockRoasterProfile() = default;
    explicit MockRoasterProfile(const MockProfileConfig &config);

    // Re-initialise the profile (also used when start() is called again).
    void reset(const MockProfileConfig &config);

    /*
     * Advance to `elapsed_ms` (monotonic milliseconds since start) and return
     * the sample the mock link should publish. The first call returns the
     * scenario's start temperature.
     */
    MockSample next(std::uint32_t elapsed_ms);

    // Current scenario configuration (after default resolution).
    const MockProfileConfig &config() const
    {
        return config_;
    }

    // Decode the generated raw code with the emitted family and compare it to
    // the requested temperature. Useful as a generation-side sanity check.
    bool self_check(const MockSample &sample, float tolerance_c = 1.5f) const;

    // Inverse curves: raw ADC code that decodes to `temperature_c` on the
    // given family. Exposed for the host tests.
    static std::uint16_t encode_raw(float temperature_c, RoasterFamily family);

    // Forward curves used by self_check().
    static float decode_low_c(std::uint16_t raw);
    static float decode_high_c(std::uint16_t raw);

  private:
    void apply_scenario_defaults();
    float resolved_start_c() const;
    float resolved_target_c() const;
    void fill_sample(float temperature_c, MockSample &sample) const;
    MockSample full_roast_sample(std::uint32_t elapsed_ms) const;

    MockProfileConfig config_{};
    bool initialised_ = false;
    bool have_last_ms_ = false;
    std::uint32_t last_ms_ = 0;
    float current_c_ = 0.0f;
    int direction_ = 1;
    bool holding_ = false;
    std::uint32_t hold_start_ms_ = 0;
    // HotCharge: false while dropping to the charge/drop temperature, true
    // while climbing back to the roast target.
    bool hot_charge_reheating_ = false;
};

} // namespace cubean
