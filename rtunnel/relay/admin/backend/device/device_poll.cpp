#include "device/device_poll.hpp"

#include <unistd.h>

namespace device_poll {

bool pollUntil(int interval_ms, int wait_ms, const std::function<bool()>& take) {
    if (interval_ms <= 0) interval_ms = kFastMs;
    if (wait_ms < 0) wait_ms = 0;
    int loops = wait_ms / interval_ms;
    for (int i = 0; i < loops; ++i) {
        usleep((useconds_t)interval_ms * 1000);
        if (take()) return true;
    }
    return false;
}

}  // namespace device_poll
