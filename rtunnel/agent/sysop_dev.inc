json opUsb(const json&) {
    const std::string base = "/sys/bus/usb/devices";
    json rows = json::array();
    std::vector<std::string> names = listDir(base);
    for (size_t i = 0; i < names.size(); ++i) {
        std::string dir = base + "/" + names[i];
        std::string vid = trim(readFile(dir + "/idVendor", 32));
        if (vid.empty()) continue;   // 只有接口节点没有 idVendor
        json r;
        r["node"] = names[i];
        r["vendor_id"] = vid;
        r["product_id"] = trim(readFile(dir + "/idProduct", 32));
        std::string product = trim(readFile(dir + "/product", 256));
        r["product"] = product.empty() ? trim(readFile(dir + "/manufacturer", 256)) : product;
        r["manufacturer"] = trim(readFile(dir + "/manufacturer", 256));
        r["bus"] = atoll(trim(readFile(dir + "/busnum", 16)).c_str());
        r["dev"] = atoll(trim(readFile(dir + "/devnum", 16)).c_str());
        r["speed"] = trim(readFile(dir + "/speed", 16));
        rows.push_back(r);
    }
    json d;
    d["rows"] = rows;
    d["count"] = (long long)rows.size();
    return okData("usb", d);
}

// 按外设分组拆成三个片段，顺序 include 展开；都在同一个匿名命名空间里。
#include "sysop_dev_gpio.inc"
#include "sysop_dev_wireless.inc"
#include "sysop_dev_bus.inc"
