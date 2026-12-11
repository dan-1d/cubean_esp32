/*
 * Two-state temperature-curve override for the physical curve button.
 *
 * Pure C++ (no ESP-IDF includes) so the toggle rule can be unit-tested on the
 * host. The button starts in Auto (the metric handler's continuity-based
 * selection); the first press forces HIGH, the next LOW, then HIGH again.
 */
#pragma once

#include "cubean_metrics.hpp"

namespace cubean
{

class TemperatureCurveToggle
{
  public:
    explicit TemperatureCurveToggle(TemperatureCurve initial = TemperatureCurve::Auto) : curve_(initial)
    {
    }

    // Advance to the other forced curve and return it. Auto (the initial state)
    // counts as "not HIGH", so the first press selects HIGH - the setting that
    // fixes a roaster that is already in the upper temperature range.
    TemperatureCurve press()
    {
        curve_ = curve_ == TemperatureCurve::High ? TemperatureCurve::Low : TemperatureCurve::High;
        return curve_;
    }

    TemperatureCurve curve() const
    {
        return curve_;
    }

  private:
    TemperatureCurve curve_;
};

} // namespace cubean
