/*
 * Generic WS2812 RGB LED controller.
 *
 * This header deliberately avoids ESP-IDF includes so the color type and the
 * API can be used by host-testable code. The implementation is hidden in a
 * pimpl that owns the RMT TX channel and the WS2812 encoder.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace led_control
{

/* One 8-bit-per-channel RGB color. The driver converts to the WS2812 GRB order. */
struct Rgb
{
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;

    friend bool operator==(const Rgb &lhs, const Rgb &rhs)
    {
        return lhs.r == rhs.r && lhs.g == rhs.g && lhs.b == rhs.b;
    }
    friend bool operator!=(const Rgb &lhs, const Rgb &rhs)
    {
        return !(lhs == rhs);
    }
};

struct Ws2812Config
{
    // GPIO driving the WS2812 data line. Must be a valid output-capable GPIO.
    int gpio = -1;

    // Number of cascaded pixels. The status LED uses one.
    std::uint16_t led_count = 1;

    // RMT resolution. 10 MHz gives 100 ns per tick, enough for WS2812 timing.
    std::uint32_t resolution_hz = 10000000;

    // RMT TX memory block size in symbols. 64 matches the Espressif example.
    std::uint16_t mem_block_symbols = 64;

    // Pending RMT transactions.
    std::uint8_t trans_queue_depth = 4;
};

/*
 * WS2812 driver: owns the RMT channel, keeps a GRB frame buffer and transmits
 * it on show(). All methods are thread-safe; show() serializes transmissions.
 */
class Ws2812
{
  public:
    explicit Ws2812(const Ws2812Config &config);
    ~Ws2812();

    Ws2812(const Ws2812 &) = delete;
    Ws2812 &operator=(const Ws2812 &) = delete;

    // Create the RMT channel/encoder and enable transmission.
    bool start();

    // Disable and release the RMT channel/encoder. Idempotent.
    void stop();

    // Update one pixel in the in-memory frame. Returns false if index is out of range.
    bool set_pixel(std::uint16_t index, Rgb color);

    // Set every pixel in the in-memory frame.
    bool set_all(Rgb color);

    // Encode and transmit the in-memory frame, including the 50 us reset pulse.
    bool show();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace led_control
