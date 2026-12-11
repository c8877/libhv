#include "sysop_common.hpp"

namespace {

// 业务实现只有一份：插件的 .cpp 与 helper 的合并入口都 include 这个 .inc，
// 避免改了一处、另一处还是旧逻辑。
#include "sysop_dev.inc"

} // namespace

namespace rtsysop {

json runGroupDev(const std::string& op, const json& params) {
    return runGuarded(op, params, [&]() -> json {
        if (op == "usb") return opUsb(params);
        if (op == "gpio") return opGpio(params);
        if (op == "gpio_read") return opGpioRead(params);
        if (op == "gpio_apply") return opGpioApply(params);
        if (op == "gpio_release") return opGpioRelease(params);
        if (op == "wpa") return opWpa(params);
        if (op == "wifi") return opWifi(params);
        if (op == "wifi_set") return opWifiSet(params);
        if (op == "modem") return opModem(params);
        if (op == "modem_set") return opModemSet(params);
        if (op == "ble") return opBle(params);
        if (op == "ble_set") return opBleSet(params);
        if (op == "i2c") return opI2c(params);
        if (op == "spi") return opSpi();
        if (op == "serial") return opSerial(params);
        return fail(op.empty() ? "unknown" : op, "不支持的操作");
    });
}

} // namespace rtsysop
