#include "SerialCustomBaud.hpp"

#if defined(MAYAFLUX_PLATFORM_LINUX)

#include <asm/termbits.h>
#include <sys/ioctl.h>

namespace MayaFlux::Core::detail {

int set_custom_baud(int fd, uint32_t baud)
{
    termios2 settings {};
    if (::ioctl(fd, TCGETS2, &settings) != 0) {
        return errno;
    }

    settings.c_cflag &= ~static_cast<tcflag_t>(CBAUD);
    settings.c_cflag |= BOTHER;
    settings.c_ispeed = baud;
    settings.c_ospeed = baud;

    return ::ioctl(fd, TCSETS2, &settings) == 0 ? 0 : errno;
}

}

#elif defined(MAYAFLUX_PLATFORM_MACOS)

#include <IOKit/serial/ioss.h>
#include <sys/ioctl.h>
#include <termios.h>

namespace MayaFlux::Core::detail {

int set_custom_baud(int fd, uint32_t baud)
{
    speed_t speed = baud;
    if (::ioctl(fd, IOSSIOSPEED, &speed) == 0) {
        return 0;
    }
    if (errno != ENOTTY) {
        return errno;
    }

    termios settings {};
    if (::tcgetattr(fd, &settings) != 0 || ::cfsetspeed(&settings, baud) != 0
        || ::tcsetattr(fd, TCSANOW, &settings) != 0) {
        return errno;
    }
    return 0;
}

}

#else

namespace MayaFlux::Core::detail {

int set_custom_baud(int, uint32_t)
{
    return ENOTSUP;
}

}

#endif
