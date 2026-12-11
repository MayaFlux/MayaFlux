#include "HIDSession.hpp"

#include <hidapi.h>

#if defined(MAYAFLUX_PLATFORM_MACOS)
#include <hidapi_darwin.h>
#endif

namespace MayaFlux::Core {

HIDSession::HIDSession()
    : m_valid(hid_init() == 0)
{
#if defined(MAYAFLUX_PLATFORM_MACOS)
    if (m_valid) {
        hid_darwin_set_open_exclusive(0);
    }
#endif
}

HIDSession::~HIDSession()
{
    if (m_valid) {
        hid_exit();
    }
}

HIDBus HIDSession::bus_of(int bus_type)
{
    switch (bus_type) {
    case HID_API_BUS_USB:
        return HIDBus::USB;
    case HID_API_BUS_BLUETOOTH:
        return HIDBus::BLUETOOTH;
    case HID_API_BUS_I2C:
        return HIDBus::I2C;
    case HID_API_BUS_SPI:
        return HIDBus::SPI;
    default:
        return HIDBus::UNKNOWN;
    }
}

} // namespace MayaFlux::Core
