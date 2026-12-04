/*
 * Factory for the Cubean UART interface.
 */
#include "cubean_uart_interface.hpp"

#include <memory>

#include "uart_transport.hpp"

namespace cubean
{

std::unique_ptr<CubeanUartInterface> CubeanUartInterface::create(const CubeanUartConfig &config)
{
    switch (config.transport)
    {
    case Transport::SerialPort:
        return std::make_unique<QemuUartInterface>();
    case Transport::Pins:
    default:
        return std::make_unique<HardwareUartInterface>();
    }
}

} // namespace cubean
