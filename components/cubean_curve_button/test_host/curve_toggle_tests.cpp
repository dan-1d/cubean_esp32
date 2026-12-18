/*
 * Host unit tests for the curve-button toggle rule.
 *
 * Built and run by `make test-curve-toggle` (host g++, no ESP-IDF, no
 * FreeRTOS).
 *
 * The board's BOOT/"B" button must fix the "roaster already in the upper
 * temperature range" case: the first press forces the HIGH curve, the second
 * LOW, and so on. Auto is the boot state and is never returned by a press.
 *
 * No test framework is used (the repository has none); failures print and the
 * process exits 1.
 */
#include <cstdio>
#include <cstdlib>

#include "cubean_temperature_curve_toggle.hpp"

namespace
{

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char *expression, int line)
{
    ++g_checks;
    if (!condition)
    {
        ++g_failures;
        std::printf("FAIL line %d: %s\n", line, expression);
    }
}

#define CHECK(condition) check((condition), #condition, __LINE__)

/* First press selects HIGH so a hot roaster decodes correctly. */
void test_first_press_selects_high()
{
    cubean::TemperatureCurveToggle toggle;
    CHECK(toggle.curve() == cubean::TemperatureCurve::Auto);
    CHECK(toggle.press() == cubean::TemperatureCurve::High);
    CHECK(toggle.curve() == cubean::TemperatureCurve::High);
}

/* Subsequent presses alternate HIGH <-> LOW and never return to Auto. */
void test_press_alternates_high_low()
{
    cubean::TemperatureCurveToggle toggle;
    CHECK(toggle.press() == cubean::TemperatureCurve::High);
    CHECK(toggle.press() == cubean::TemperatureCurve::Low);
    CHECK(toggle.press() == cubean::TemperatureCurve::High);
    CHECK(toggle.press() == cubean::TemperatureCurve::Low);
}

/* Starting in LOW also goes HIGH on the first press. */
void test_low_starts_towards_high()
{
    cubean::TemperatureCurveToggle toggle(cubean::TemperatureCurve::Low);
    CHECK(toggle.press() == cubean::TemperatureCurve::High);
}

} // namespace

int main()
{
    test_first_press_selects_high();
    test_press_alternates_high_low();
    test_low_starts_towards_high();

    std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
