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

// ------------------------------------------------------------------ gpio

// ---------------------------------------------------------------- GPIO
//
// 统一走 /dev/gpiochipN 的 linehandle：sysfs export 在 STM32 这类板子上会先 claim
// pinctrl、再因 EXTI 冲突失败，把引脚漏在已申请状态，还挡住后来的字符设备申请。
// 句柄必须一直持有，关闭即释放，所以申请到的句柄按引脚号存在 map 里。
// uapi 结构自己定义：交叉工具链的 sysroot 不一定带 <linux/gpio.h>。

struct gpiohandle_request {
    unsigned int lineoffsets[64];
    unsigned int flags;
    unsigned char default_values[64];
    char consumer_label[32];
    unsigned int lines;
    int fd;
};
struct gpiohandle_data {
    unsigned char values[64];
};
struct gpioline_info {
    unsigned int line_offset;
    unsigned int flags;
    char name[32];
    char consumer[32];
};

#define RT_GPIO_GET_LINEHANDLE_IOCTL _IOWR(0xB4, 0x03, struct gpiohandle_request)
#define RT_GPIO_GET_LINEINFO_IOCTL _IOWR(0xB4, 0x02, struct gpioline_info)
#define RT_GPIOHANDLE_GET_LINE_VALUES_IOCTL _IOWR(0xB4, 0x08, struct gpiohandle_data)
#define RT_GPIOHANDLE_SET_LINE_VALUES_IOCTL _IOWR(0xB4, 0x09, struct gpiohandle_data)

#define RT_GPIOHANDLE_REQUEST_INPUT 1u
#define RT_GPIOHANDLE_REQUEST_OUTPUT 2u
#define RT_GPIOHANDLE_REQUEST_ACTIVE_LOW 4u
#define RT_GPIOHANDLE_REQUEST_OPEN_DRAIN 8u
#define RT_GPIOHANDLE_REQUEST_OPEN_SOURCE 16u

// GPIO_GET_LINEINFO_IOCTL 用的是 ABI v1 的 GPIOLINE_FLAG_*，不是 v2 的
// GPIO_V2_LINE_FLAG_*：两者位含义不同，混用会把 direction 全部读成空值。
#define RT_GPIO_LINE_KERNEL (1u << 0)
#define RT_GPIO_LINE_IS_OUT (1u << 1)
#define RT_GPIO_LINE_ACTIVE_LOW (1u << 2)
#define RT_GPIO_LINE_OPEN_DRAIN (1u << 3)
#define RT_GPIO_LINE_OPEN_SOURCE (1u << 4)

struct GpioHeld {
    int fd = -1;
    bool out = false;
    int value = 0;
    bool active_low = false;
    std::string drive = "push-pull";
};

struct GpioChip {
    int index = 0;
    std::string name;
    std::string label;
    long long base = 0;
    long long ngpio = 0;
};

std::mutex g_gpioMu;
std::map<long long, GpioHeld> g_gpioHeld;

std::vector<GpioChip> gpioChips() {
    std::vector<GpioChip> out;
    std::vector<std::string> names = listDir("/sys/class/gpio");
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i].rfind("gpiochip", 0) != 0) continue;
        std::string dir = "/sys/class/gpio/" + names[i];
        GpioChip c;
        c.index = atoi(names[i].substr(8).c_str());
        c.name = names[i];
        c.label = trim(readFile(dir + "/label", 128));
        c.base = atoll(trim(readFile(dir + "/base", 16)).c_str());
        c.ngpio = atoll(trim(readFile(dir + "/ngpio", 16)).c_str());
        if (c.ngpio > 0) out.push_back(c);
    }
    return out;
}

bool gpioChipAt(long long num, GpioChip& chip, long long& off) {
    std::vector<GpioChip> chips = gpioChips();
    for (size_t i = 0; i < chips.size(); ++i) {
        if (num >= chips[i].base && num < chips[i].base + chips[i].ngpio) {
            chip = chips[i];
            off = num - chips[i].base;
            return true;
        }
    }
    return false;
}

bool gpioChipNamed(const std::string& name, GpioChip& chip) {
    std::vector<GpioChip> chips = gpioChips();
    for (size_t i = 0; i < chips.size(); ++i) {
        if (chips[i].name == name) {
            chip = chips[i];
            return true;
        }
    }
    return false;
}

bool gpioLineInfo(const GpioChip& chip, long long off, gpioline_info& li) {
    char path[32];
    snprintf(path, sizeof path, "/dev/gpiochip%d", chip.index);
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    memset(&li, 0, sizeof li);
    li.line_offset = (unsigned int)off;
    int rc = ioctl(fd, RT_GPIO_GET_LINEINFO_IOCTL, &li);
    close(fd);
    return rc >= 0;
}

std::string gpioDriveOf(unsigned flags) {
    if (flags & RT_GPIO_LINE_OPEN_DRAIN) return "open-drain";
    if (flags & RT_GPIO_LINE_OPEN_SOURCE) return "open-source";
    return "push-pull";
}

struct GpioDebugLine {
    std::string direction;
    int value = -1;
    std::string consumer;
};

// 内核 debugfs 的 /sys/kernel/debug/gpio 会列出每条线的方向与当前电平（包括被内核
// 占用的线，linehandle ioctl 读不到它们的值）。root helper 里可读，读不到时忽略。
std::map<long long, GpioDebugLine> gpioDebugLines() {
    std::map<long long, GpioDebugLine> out;
    std::string txt = readFile("/sys/kernel/debug/gpio", 1 << 20);
    if (txt.empty()) return out;
    std::istringstream is(txt);
    std::string line;
    while (std::getline(is, line)) {
        std::string t = trim(line);
        if (t.rfind("gpio-", 0) != 0) continue;
        size_t i = 5;
        while (i < t.size() && isdigit((unsigned char)t[i])) ++i;
        if (i == 5) continue;
        long long num = atoll(t.substr(5, i - 5).c_str());
        GpioDebugLine info;
        size_t lp = t.find('(', i);
        size_t rp = lp == std::string::npos ? std::string::npos : t.rfind(')');
        if (lp != std::string::npos && rp != std::string::npos && rp > lp) {
            std::string inside = t.substr(lp + 1, rp - lp - 1);
            size_t bar = inside.find('|');
            if (bar != std::string::npos) info.consumer = trim(inside.substr(bar + 1));
        }
        if (rp != std::string::npos) {
            std::istringstream rest(t.substr(rp + 1));
            std::string a, b;
            if (rest >> a && (a == "in" || a == "out")) {
                info.direction = a;
                if (rest >> b) {
                    if (b == "hi") info.value = 1;
                    else if (b == "lo") info.value = 0;
                }
            }
        }
        out[num] = info;
    }
    return out;
}

// 申请并返回持有的 fd；失败返回 -1 并写可读原因
int gpioChardevOpen(long long num, bool outMode, int initValue, bool activeLow,
                    const std::string& drive, std::string& err) {
    GpioChip chip;
    long long off = 0;
    if (!gpioChipAt(num, chip, off)) {
        err = "引脚不在任何 gpiochip 范围内";
        return -1;
    }
    char path[32];
    snprintf(path, sizeof path, "/dev/gpiochip%d", chip.index);
    int cfd = open(path, O_RDWR | O_CLOEXEC);
    if (cfd < 0) {
        err = std::string(path) + "：" + strerror(errno);
        return -1;
    }
    gpiohandle_request req;
    memset(&req, 0, sizeof req);
    req.lineoffsets[0] = (unsigned int)off;
    req.lines = 1;
    req.flags = outMode ? RT_GPIOHANDLE_REQUEST_OUTPUT : RT_GPIOHANDLE_REQUEST_INPUT;
    if (activeLow) req.flags |= RT_GPIOHANDLE_REQUEST_ACTIVE_LOW;
    if (outMode && drive == "open-drain") req.flags |= RT_GPIOHANDLE_REQUEST_OPEN_DRAIN;
    if (outMode && drive == "open-source") req.flags |= RT_GPIOHANDLE_REQUEST_OPEN_SOURCE;
    req.default_values[0] = (unsigned char)(initValue ? 1 : 0);
    snprintf(req.consumer_label, sizeof req.consumer_label, "rtunnel-agent");
    int rc = ioctl(cfd, RT_GPIO_GET_LINEHANDLE_IOCTL, &req);
    int e = errno;
    close(cfd);
    if (rc < 0) {
        if (e == EBUSY) err = "引脚被其他程序占用";
        else if (e == EINVAL) err = "引脚不能作为 GPIO 使用（可能被复用为其他功能）";
        else err = strerror(e);
        return -1;
    }
    return req.fd;
}

bool gpioChardevSet(int fd, int value, std::string& err) {
    gpiohandle_data d;
    memset(&d, 0, sizeof d);
    d.values[0] = (unsigned char)(value ? 1 : 0);
    if (ioctl(fd, RT_GPIOHANDLE_SET_LINE_VALUES_IOCTL, &d) < 0) {
        err = std::string("写电平失败：") + strerror(errno);
        return false;
    }
    return true;
}

bool gpioChardevGet(int fd, int& value, std::string& err) {
    gpiohandle_data d;
    memset(&d, 0, sizeof d);
    if (ioctl(fd, RT_GPIOHANDLE_GET_LINE_VALUES_IOCTL, &d) < 0) {
        err = std::string("读电平失败：") + strerror(errno);
        return false;
    }
    value = d.values[0] ? 1 : 0;
    return true;
}

bool gpioChardevHeld(long long num, GpioHeld* outCopy) {
    std::lock_guard<std::mutex> lk(g_gpioMu);
    auto it = g_gpioHeld.find(num);
    if (it == g_gpioHeld.end()) return false;
    if (outCopy) *outCopy = it->second;
    return true;
}

void gpioChardevRelease(long long num) {
    std::lock_guard<std::mutex> lk(g_gpioMu);
    auto it = g_gpioHeld.find(num);
    if (it == g_gpioHeld.end()) return;
    if (it->second.fd >= 0) close(it->second.fd);
    g_gpioHeld.erase(it);
}

json opGpio(const json& p) {
    std::vector<GpioChip> chips = gpioChips();
    if (chips.empty()) {
        // 没有 gpiochip 是硬件事实，不是故障：界面显示空态即可
        json d;
        d["chips"] = json::array();
        d["lines"] = json::array();
        d["text"] = "没有可用的 gpiochip（需要 /dev/gpiochipN）";
        return okData("gpio", d);
    }
    std::map<long long, GpioHeld> held;
    {
        std::lock_guard<std::mutex> lk(g_gpioMu);
        held = g_gpioHeld;
    }
    json chipArr = json::array();
    for (size_t i = 0; i < chips.size(); ++i) {
        long long n = 0;
        for (auto it = held.begin(); it != held.end(); ++it)
            if (it->first >= chips[i].base && it->first < chips[i].base + chips[i].ngpio) ++n;
        json c;
        c["name"] = chips[i].name;
        c["label"] = chips[i].label;
        c["base"] = chips[i].base;
        c["ngpio"] = chips[i].ngpio;
        c["held"] = n;
        chipArr.push_back(c);
    }

    std::string want = getStr(p, "chip", 32);
    json lines = json::array();
    if (!want.empty()) {
        GpioChip chip;
        if (!gpioChipNamed(want, chip)) return fail("gpio", "没有这个 gpiochip");
        std::map<long long, GpioDebugLine> dbg = gpioDebugLines();
        for (long long off = 0; off < chip.ngpio; ++off) {
            long long num = chip.base + off;
            gpioline_info li;
            json l;
            l["num"] = num;
            l["offset"] = off;
            l["name"] = "";
            l["consumer"] = "";
            l["direction"] = "";
            l["active_low"] = false;
            l["drive"] = "push-pull";
            l["busy"] = false;
            if (gpioLineInfo(chip, off, li)) {
                l["name"] = trim(std::string(li.name, strnlen(li.name, sizeof li.name)));
                l["consumer"] = trim(std::string(li.consumer, strnlen(li.consumer, sizeof li.consumer)));
                l["direction"] = (li.flags & RT_GPIO_LINE_IS_OUT) ? "out" : "in";
                l["active_low"] = (li.flags & RT_GPIO_LINE_ACTIVE_LOW) != 0;
                l["drive"] = gpioDriveOf(li.flags);
                l["busy"] = (li.flags & RT_GPIO_LINE_KERNEL) != 0;
            }
            auto dit = dbg.find(num);
            if (dit != dbg.end()) {
                if (!dit->second.direction.empty()) l["direction"] = dit->second.direction;
                if (dit->second.value >= 0) l["value"] = dit->second.value;
                if (l["consumer"].get<std::string>().empty() && !dit->second.consumer.empty())
                    l["consumer"] = dit->second.consumer;
            }
            if (l["value"].is_null() && !l["busy"].get<bool>()) {
                // 未被内核占用的线可像 gpio_read 一样临时申请为输入读一次电平，读完立即释放
                std::string err;
                int rfd = gpioChardevOpen(num, false, 0, false, "push-pull", err);
                if (rfd >= 0) {
                    int v = 0;
                    if (gpioChardevGet(rfd, v, err)) l["value"] = v;
                    close(rfd);
                }
            }
            auto hit = held.find(num);
            l["ours"] = (hit != held.end());
            if (hit != held.end()) {
                int v = hit->second.value;
                std::string ignored;
                gpioChardevGet(hit->second.fd, v, ignored);
                l["value"] = v;
                l["direction"] = hit->second.out ? "out" : "in";
                l["active_low"] = hit->second.active_low;
                l["drive"] = hit->second.drive;
                l["busy"] = true;
            }
            lines.push_back(l);
        }
    }
    json d;
    d["chips"] = chipArr;
    d["lines"] = lines;
    d["chip"] = want;
    return okData("gpio", d);
}

json opGpioRead(const json& p) {
    long long num = 0;
    if (!getInt(p, "num", num) || num < 0 || num > 1048575)
        return fail("gpio_read", "GPIO 编号不合法");
    GpioChip chip;
    long long off = 0;
    if (!gpioChipAt(num, chip, off)) return fail("gpio_read", "引脚不在任何 gpiochip 范围内");
    std::string err;
    GpioHeld h;
    if (gpioChardevHeld(num, &h)) {
        int v = h.value;
        if (!gpioChardevGet(h.fd, v, err)) return fail("gpio_read", err);
        json d;
        d["num"] = num;
        d["value"] = v;
        d["direction"] = h.out ? "out" : "in";
        d["ours"] = true;
        return okData("gpio_read", d);
    }
    // 没有句柄时临时按输入读一次，读完立即释放
    int fd = gpioChardevOpen(num, false, 0, false, "push-pull", err);
    if (fd < 0) return fail("gpio_read", "读取失败：" + err);
    int v = 0;
    bool ok = gpioChardevGet(fd, v, err);
    close(fd);
    if (!ok) return fail("gpio_read", err);
    json d;
    d["num"] = num;
    d["value"] = v;
    d["direction"] = "in";
    d["ours"] = false;
    return okData("gpio_read", d);
}

json opGpioApply(const json& p) {
    json out;
    if (!rootOnly("gpio_apply", out)) return out;
    long long num = 0;
    if (!getInt(p, "num", num) || num < 0 || num > 1048575)
        return fail("gpio_apply", "GPIO 编号不合法");
    GpioChip chip;
    long long off = 0;
    if (!gpioChipAt(num, chip, off)) return fail("gpio_apply", "引脚不在任何 gpiochip 范围内");
    std::string dir = getStr(p, "direction", 8);
    if (dir != "in" && dir != "out") return fail("gpio_apply", "direction 只能是 in/out");
    long long value = 0;
    if (!getInt(p, "value", value)) value = 0;
    if (value != 0 && value != 1) return fail("gpio_apply", "value 只能是 0 或 1");
    long long activeLow = 0;
    getInt(p, "active_low", activeLow);
    std::string drive = getStr(p, "drive", 16);
    if (drive.empty()) drive = "push-pull";
    if (drive != "push-pull" && drive != "open-drain" && drive != "open-source")
        return fail("gpio_apply", "drive 只能是 push-pull/open-drain/open-source");
    bool outMode = (dir == "out");

    GpioHeld h;
    bool wasHeld = gpioChardevHeld(num, &h);
    if (wasHeld && h.out == outMode && h.active_low == (activeLow != 0) &&
        (!outMode || h.drive == drive)) {
        // 只改了电平：不重新申请，直接写值
        int now = h.value;
        std::string err;
        if (outMode) {
            if (!gpioChardevSet(h.fd, (int)value, err)) return fail("gpio_apply", err);
            now = (int)value;
        } else {
            gpioChardevGet(h.fd, now, err);
        }
        {
            std::lock_guard<std::mutex> lk(g_gpioMu);
            auto it = g_gpioHeld.find(num);
            if (it != g_gpioHeld.end()) it->second.value = now;
        }
        json d;
        d["num"] = num;
        d["direction"] = dir;
        d["value"] = now;
        d["active_low"] = (activeLow != 0);
        d["drive"] = drive;
        d["ours"] = true;
        return okData("gpio_apply", d);
    }

    if (wasHeld) gpioChardevRelease(num);
    std::string err;
    int fd = gpioChardevOpen(num, outMode, (int)value, activeLow != 0, drive, err);
    if (fd < 0)
        return fail("gpio_apply", std::string("申请失败：") + err + (wasHeld ? "（引脚已释放）" : ""));
    int now = (int)value;
    if (!outMode) gpioChardevGet(fd, now, err);
    GpioHeld nh;
    nh.fd = fd;
    nh.out = outMode;
    nh.value = now;
    nh.active_low = (activeLow != 0);
    nh.drive = drive;
    {
        std::lock_guard<std::mutex> lk(g_gpioMu);
        g_gpioHeld[num] = nh;
    }
    json d;
    d["num"] = num;
    d["direction"] = dir;
    d["value"] = now;
    d["active_low"] = (activeLow != 0);
    d["drive"] = drive;
    d["ours"] = true;
    return okData("gpio_apply", d);
}

json opGpioRelease(const json& p) {
    json out;
    if (!rootOnly("gpio_release", out)) return out;
    long long num = 0;
    if (!getInt(p, "num", num) || num < 0 || num > 1048575)
        return fail("gpio_release", "GPIO 编号不合法");
    if (!gpioChardevHeld(num, NULL)) return fail("gpio_release", "该引脚没有被本 agent 申请");
    gpioChardevRelease(num);
    json d;
    d["num"] = num;
    return okData("gpio_release", d);
}


json opWpa(const json& p) {
    json ifaces = json::array();
    std::vector<std::string> names = listDir("/sys/class/net");
    for (size_t i = 0; i < names.size(); ++i) {
        if (isDir("/sys/class/net/" + names[i] + "/wireless")) ifaces.push_back(names[i]);
    }
    std::string iface = getStr(p, "iface", 32);
    if (iface.empty() && ifaces.size() > 0) iface = ifaces[0].get<std::string>();
    json d;
    d["ifaces"] = ifaces;
    d["iface"] = iface;
    d["status"] = json::object();
    d["text"] = "";
    if (iface.empty()) return okData("wpa", d);
    if (iface.size() > 15 || iface.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != std::string::npos)
        return fail("wpa", "接口名不合法");

    if (toolExists("wpa_cli")) {
        CmdOut r = runCmd(std::vector<std::string>{"wpa_cli", "-i", iface, "status"}, 4000, 16384);
        if (r.ran && !trim(r.out).empty()) {
            json st = json::object();
            std::istringstream is(r.out);
            std::string line;
            while (std::getline(is, line)) {
                size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                st[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
            }
            d["status"] = st;
            return okData("wpa", d);
        }
        std::string msg = trim(r.err.empty() ? r.out : r.err);
        if (!msg.empty()) d["text"] = msg;
        return okData("wpa", d);
    }
    if (toolExists("iw")) {
        CmdOut r = runCmd(std::vector<std::string>{"iw", "dev", iface, "link"}, 4000, 16384);
        d["text"] = r.ran ? trim(r.out + r.err) : "iw 启动失败";
        return okData("wpa", d);
    }
    d["text"] = "找不到 wpa_cli / iw，只能列出无线接口";
    return okData("wpa", d);
}

// ------------------------------------------------------------- wifi / modem / ble
//
// 外设三类：Wi-Fi（wpa_supplicant）、蜂窝（ModemManager）、蓝牙（BlueZ）。
// 读操作只列状态，扫描是显式 action；写操作单独成 op，relay 按 device.sysop.write 拦。
// 没有硬件时也返回 ok，界面据此显示「未检测到」而不是报错。


static bool validPeripheralName(const std::string& s) {
    if (s.empty() || s.size() > 15) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-' || c == ':')) return false;
    }
    return true;
}

static std::string ifaceAddr4(const std::string& iface) {
    CmdOut r = runCmd(std::vector<std::string>{"ip", "-4", "-o", "addr", "show", "dev", iface}, 3000, 8192);
    size_t p = r.out.find("inet ");
    if (p == std::string::npos) return std::string();
    size_t e = r.out.find_first_of(" \t\n", p + 5);
    std::string cidr = r.out.substr(p + 5, e == std::string::npos ? std::string::npos : e - p - 5);
    size_t slash = cidr.find('/');
    return slash == std::string::npos ? cidr : cidr.substr(0, slash);
}

static json parseKvText(const std::string& text, char sep = '=') {
    json st = json::object();
    std::istringstream is(text);
    std::string line;
    while (std::getline(is, line)) {
        size_t eq = line.find(sep);
        if (eq == std::string::npos) continue;
        std::string k = trim(line.substr(0, eq));
        if (k.empty()) continue;
        st[k] = trim(line.substr(eq + 1));
    }
    return st;
}

// /proc/net/wireless: wlan0: 0000  53.  -47.  -256 ...
static std::string wifiSignalOf(const std::string& iface) {
    std::istringstream is(readFile("/proc/net/wireless", 32768));
    std::string line;
    while (std::getline(is, line)) {
        if (line.compare(0, iface.size(), iface) != 0) continue;
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::istringstream fs(line.substr(colon + 1));
        std::string status, link, level;
        if (!(fs >> status >> link >> level)) continue;
        if (!level.empty() && level[level.size() - 1] == '.') level.resize(level.size() - 1);
        return level;
    }
    return std::string();
}

static std::vector<std::string> wirelessIfaces() {
    std::vector<std::string> out;
    std::vector<std::string> names = listDir("/sys/class/net");
    for (size_t i = 0; i < names.size(); ++i) {
        if (isDir("/sys/class/net/" + names[i] + "/wireless")) out.push_back(names[i]);
    }
    return out;
}

static std::string lastLine(const std::string& s) {
    std::string t = trim(s);
    size_t p = t.find_last_of('\n');
    return p == std::string::npos ? t : trim(t.substr(p + 1));
}

json opWifi(const json& p) {
    std::string action = getStr(p, "action", 16);
    std::vector<std::string> names = wirelessIfaces();
    std::string iface = getStr(p, "iface", 32);
    if (iface.empty() && !names.empty()) iface = names[0];

    json d;
    d["iface"] = iface;
    d["tool"] = toolExists("wpa_cli") ? "wpa_cli" : (toolExists("iw") ? "iw" : "");

    json rows = json::array();
    for (size_t i = 0; i < names.size(); ++i) {
        json r;
        r["name"] = names[i];
        r["state"] = trim(readFile("/sys/class/net/" + names[i] + "/operstate", 32));
        r["ip"] = ifaceAddr4(names[i]);
        r["signal"] = wifiSignalOf(names[i]);
        r["ssid"] = "";
        r["bssid"] = "";
        r["wpa_state"] = "";
        if (toolExists("wpa_cli")) {
            CmdOut s = runCmd(std::vector<std::string>{"wpa_cli", "-i", names[i], "status"}, 3000, 16384);
            json st = parseKvText(s.out);
            r["ssid"] = st.value("ssid", std::string());
            r["bssid"] = st.value("bssid", std::string());
            r["wpa_state"] = st.value("wpa_state", std::string());
            r["key_mgmt"] = st.value("key_mgmt", std::string());
        } else if (toolExists("iw")) {
            CmdOut s = runCmd(std::vector<std::string>{"iw", "dev", names[i], "link"}, 3000, 8192);
            std::istringstream is(s.out);
            std::string line;
            while (std::getline(is, line)) {
                size_t c = line.find(':');
                if (c == std::string::npos) continue;
                std::string k = trim(line.substr(0, c));
                std::string v = trim(line.substr(c + 1));
                if (k == "SSID") r["ssid"] = v;
                else if (k == "Connected to") r["bssid"] = v;
            }
        }
        rows.push_back(r);
    }
    d["interfaces"] = rows;

    if (action != "scan") return okData("wifi", d);
    d["scan"] = json::array();
    if (iface.empty()) {
        // 没有硬件不是错误：界面显示「未检测到」，用户不用为别人的机器背一个红条
        d["text"] = "没有无线接口（/sys/class/net 下没有 wireless）";
        return okData("wifi", d);
    }
    if (!validPeripheralName(iface)) return fail("wifi", "接口名不合法");

    json found = json::array();
    if (toolExists("wpa_cli")) {
        CmdOut sc = runCmd(std::vector<std::string>{"wpa_cli", "-i", iface, "scan"}, 6000, 8192);
        std::string out;
        for (int i = 0; i < 8; ++i) {
            usleep(400000);
            CmdOut r = runCmd(std::vector<std::string>{"wpa_cli", "-i", iface, "scan_results"}, 4000, 65536);
            out = r.out;
            size_t first = out.find('\n');
            if (first != std::string::npos && out.find('\n', first + 1) != std::string::npos) break;
        }
        std::istringstream is(out);
        std::string line;
        bool header = true;
        while (std::getline(is, line)) {
            if (header) { header = false; if (line.rfind("bssid", 0) == 0) continue; }
            if (line.empty()) continue;
            std::vector<std::string> f;
            std::string cur;
            for (size_t i = 0; i <= line.size(); ++i) {
                if (i == line.size() || line[i] == '\t') { f.push_back(cur); cur.clear(); }
                else cur.push_back(line[i]);
            }
            if (f.size() < 5) continue;
            json r;
            r["bssid"] = trim(f[0]);
            r["freq"] = atoi(trim(f[1]).c_str());
            r["signal"] = atoi(trim(f[2]).c_str());
            r["flags"] = trim(f[3]);
            r["ssid"] = trim(f[4]);
            found.push_back(r);
        }
        if (found.empty() && !sc.ran) d["text"] = trim(sc.err.empty() ? sc.out : sc.err);
    } else if (toolExists("iw")) {
        CmdOut r = runCmd(std::vector<std::string>{"iw", "dev", iface, "scan"}, 15000, 131072);
        json cur;
        std::istringstream is(r.out);
        std::string line;
        while (std::getline(is, line)) {
            std::string t = trim(line);
            if (t.rfind("BSS ", 0) == 0) {
                if (!cur.is_null() && cur.contains("bssid")) found.push_back(cur);
                cur = json::object();
                std::string b = t.substr(4);
                size_t sp = b.find(' ');
                cur["bssid"] = sp == std::string::npos ? b : b.substr(0, sp);
                cur["ssid"] = "";
                cur["signal"] = 0;
                cur["freq"] = 0;
            } else if (!cur.is_null()) {
                if (t.rfind("freq:", 0) == 0) cur["freq"] = atoi(trim(t.substr(5)).c_str());
                else if (t.rfind("signal:", 0) == 0) cur["signal"] = (int)(atof(trim(t.substr(7)).c_str()));
                else if (t.rfind("SSID:", 0) == 0) cur["ssid"] = trim(t.substr(5));
            }
        }
        if (!cur.is_null() && cur.contains("bssid")) found.push_back(cur);
    } else {
        d["text"] = "没有 wpa_cli / iw，无法扫描";
    }
    d["scan"] = found;
    return okData("wifi", d);
}

json opWifiSet(const json& p) {
    std::string action = getStr(p, "action", 16);
    std::vector<std::string> names = wirelessIfaces();
    std::string iface = getStr(p, "iface", 32);
    if (iface.empty() && !names.empty()) iface = names[0];
    if (iface.empty()) return fail("wifi_set", "没有无线接口");
    if (!validPeripheralName(iface)) return fail("wifi_set", "接口名不合法");
    if (!toolExists("wpa_cli")) return fail("wifi_set", "设备上没有 wpa_cli（wpa_supplicant 未安装）");

    if (action == "disconnect") {
        CmdOut r = runCmd(std::vector<std::string>{"wpa_cli", "-i", iface, "disconnect"}, 6000, 8192);
        std::string out = trim(r.out);
        if (out.find("FAIL") != std::string::npos)
            return fail("wifi_set", "断开失败：" + out);
        json d;
        d["iface"] = iface;
        d["text"] = out;
        return okData("wifi_set", d);
    }
    if (action != "connect") return fail("wifi_set", "action 只能是 connect / disconnect");

    std::string ssid = getStr(p, "ssid", 64);
    std::string psk = getStr(p, "psk", 128);
    if (ssid.empty()) return fail("wifi_set", "SSID 不能为空");
    if (ssid.size() > 32) return fail("wifi_set", "SSID 最长 32 字节");
    if (ssid.find('"') != std::string::npos || ssid.find('\n') != std::string::npos)
        return fail("wifi_set", "SSID 含有非法字符");
    bool open = psk.empty();
    bool hex = psk.size() == 64;
    if (!open) {
        if (psk.size() < 8 || psk.size() > 63)
            return fail("wifi_set", "密码需要 8–63 个字符（或 64 位十六进制）");
        if (hex) {
            for (size_t i = 0; i < psk.size(); ++i)
                if (!isxdigit((unsigned char)psk[i])) { hex = false; break; }
        }
        if (psk.find('"') != std::string::npos || psk.find('\n') != std::string::npos)
            return fail("wifi_set", "密码含有非法字符");
    }

    CmdOut add = runCmd(std::vector<std::string>{"wpa_cli", "-i", iface, "add_network"}, 5000, 8192);
    std::string idText = lastLine(add.out);
    if (idText.empty() || idText.find("FAIL") != std::string::npos)
        return fail("wifi_set", "创建网络失败：" + (idText.empty() ? trim(add.err) : idText));
    int id = atoi(idText.c_str());
    if (id < 0) return fail("wifi_set", "创建网络失败：" + idText);

    auto run1 = [&](std::initializer_list<std::string> args, std::string& err) {
        CmdOut r = runCmd(std::vector<std::string>(args), 6000, 8192);
        std::string out = trim(r.out);
        if (out.find("FAIL") != std::string::npos || (!r.ran && !r.err.empty())) {
            err = out.empty() ? trim(r.err) : out;
            return false;
        }
        return true;
    };
    std::string err;
    if (!run1({"wpa_cli", "-i", iface, "set_network", std::to_string(id), "ssid", "\"" + ssid + "\""}, err))
        return fail("wifi_set", "设置 SSID 失败：" + err);
    if (open) {
        if (!run1({"wpa_cli", "-i", iface, "set_network", std::to_string(id), "key_mgmt", "NONE"}, err))
            return fail("wifi_set", "设置开放网络失败：" + err);
    } else if (!run1({"wpa_cli", "-i", iface, "set_network", std::to_string(id), "psk", "\"" + psk + "\""}, err)) {
        return fail("wifi_set", "设置密码失败：" + err);
    }
    if (!run1({"wpa_cli", "-i", iface, "enable_network", std::to_string(id)}, err))
        return fail("wifi_set", "启用网络失败：" + err);
    if (!run1({"wpa_cli", "-i", iface, "select_network", std::to_string(id)}, err))
        return fail("wifi_set", "连接失败：" + err);
    // save_config 失败不影响当前连接，只是重启后要重连
    CmdOut sv = runCmd(std::vector<std::string>{"wpa_cli", "-i", iface, "save_config"}, 5000, 8192);
    json d;
    d["iface"] = iface;
    d["ssid"] = ssid;
    d["network"] = id;
    d["saved"] = trim(sv.out).find("OK") != std::string::npos;
    return okData("wifi_set", d);
}

static std::string modemProfilePath() {
    const char* p = getenv("RTUNNEL_MODEM_PROFILE");
    if (p != nullptr && p[0] != 0) return std::string(p);
    const char* fp = getenv("RTUNNEL_FP_FILE");
    if (fp != nullptr && fp[0] != 0) {
        std::string s(fp);
        size_t slash = s.find_last_of('/');
        if (slash != std::string::npos) return s.substr(0, slash) + "/rtunnel-modem.json";
    }
    return std::string("/opt/data/etc/rtunnel-modem.json");
}

static json modemProfileLoad() {
    std::string text = readFile(modemProfilePath(), 8192);
    json j = json::parse(text, nullptr, false);
    return j.is_discarded() || !j.is_object() ? json::object() : j;
}

static bool modemProfileSave(const json& prof, std::string& err) {
    std::string path = modemProfilePath();
    std::string body = prof.dump(2) + "\n";
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        err = path + "：" + strerror(errno);
        return false;
    }
    ssize_t n = write(fd, body.data(), body.size());
    int e = errno;
    close(fd);
    if (n != (ssize_t)body.size()) {
        err = std::string("写入失败：") + strerror(e);
        return false;
    }
    return true;
}

static std::vector<std::string> cellularIfaces() {
    std::vector<std::string> out;
    std::vector<std::string> names = listDir("/sys/class/net");
    for (size_t i = 0; i < names.size(); ++i) {
        const std::string& n = names[i];
        if (n.rfind("wwan", 0) == 0 || n.rfind("ppp", 0) == 0 || n.rfind("rmnet", 0) == 0)
            out.push_back(n);
    }
    return out;
}

// mmcli -m N -K 输出 key=value；值本身可能带 =，只切第一个。
static json modemDetail(int idx) {
    json m;
    m["index"] = idx;
    CmdOut r = runCmd(std::vector<std::string>{"mmcli", "-m", std::to_string(idx), "-K"}, 8000, 65536);
    json kv = parseKvText(r.out);
    auto pick = [&kv](const char* key) {
        auto it = kv.find(key);
        return it == kv.end() ? std::string() : it->get<std::string>();
    };
    m["manufacturer"] = pick("modem.generic.manufacturer");
    m["model"] = pick("modem.generic.model");
    m["state"] = pick("modem.generic.state");
    m["power"] = pick("modem.generic.power-state");
    m["operator"] = pick("modem.generic.operator-name");
    m["registration"] = pick("modem.3gpp.registration-state");
    m["access"] = pick("modem.generic.access-technologies");
    m["imei"] = pick("modem.3gpp.imei");
    m["signal"] = atoi(pick("modem.generic.signal-quality.value").c_str());
    m["sim"] = pick("modem.generic.sim");
    m["own_number"] = pick("modem.generic.own-numbers.value[1]");
    if (m["own_number"].get<std::string>().empty()) m["own_number"] = pick("modem.generic.own-numbers.value[0]");
    return m;
}

json opModem(const json&) {
    json d;
    d["tool"] = toolExists("mmcli") ? "mmcli" : "";
    json modems = json::array();
    if (toolExists("mmcli")) {
        CmdOut list = runCmd(std::vector<std::string>{"mmcli", "-L"}, 5000, 16384);
        std::istringstream is(list.out);
        std::string line;
        while (std::getline(is, line)) {
            size_t p = line.find("/Modem/");
            if (p == std::string::npos) continue;
            int idx = atoi(line.c_str() + p + 7);
            modems.push_back(modemDetail(idx));
        }
    }
    d["modems"] = modems;

    json ifs = json::array();
    std::vector<std::string> names = cellularIfaces();
    for (size_t i = 0; i < names.size(); ++i) {
        json r;
        r["name"] = names[i];
        r["state"] = trim(readFile("/sys/class/net/" + names[i] + "/operstate", 32));
        r["ip"] = ifaceAddr4(names[i]);
        ifs.push_back(r);
    }
    d["interfaces"] = ifs;

    json prof = modemProfileLoad();
    json out;
    out["apn"] = prof.value("apn", std::string());
    out["username"] = prof.value("username", std::string());
    out["has_password"] = !prof.value("password", std::string()).empty();
    out["saved"] = !out["apn"].get<std::string>().empty();
    d["profile"] = out;
    if (!toolExists("mmcli")) d["hint"] = "没有 mmcli（ModemManager），只能看到蜂窝网口，不能拨号";
    else if (modems.empty()) d["hint"] = "ModemManager 没发现模块；确认 4G 模块已上电、USB/PCIe 识别正常";
    return okData("modem", d);
}

json opModemSet(const json& p) {
    std::string action = getStr(p, "action", 16);
    if (!toolExists("mmcli")) return fail("modem_set", "设备上没有 mmcli（ModemManager）");

    int idx = -1;
    if (p.is_object() && p.contains("modem")) {
        if (p["modem"].is_number()) idx = p["modem"].get<int>();
        else idx = atoi(p["modem"].get<std::string>().c_str());
    }
    if (idx < 0) {
        CmdOut list = runCmd(std::vector<std::string>{"mmcli", "-L"}, 5000, 16384);
        size_t at = list.out.find("/Modem/");
        if (at != std::string::npos) idx = atoi(list.out.c_str() + at + 7);
    }

    json prof = modemProfileLoad();
    if (action == "save" || action == "connect") {
        std::string apn = getStr(p, "apn", 64);
        if (apn.empty()) apn = prof.value("apn", std::string());
        if (apn.empty()) return fail("modem_set", "APN 不能为空（例如 cmnet / 3gnet / internet）");
        for (size_t i = 0; i < apn.size(); ++i) {
            char c = apn[i];
            if (!(isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_'))
                return fail("modem_set", "APN 只允许字母、数字、点、连字符和下划线");
        }
        std::string user = getStr(p, "username", 64);
        std::string pass = getStr(p, "password", 64);
        if (user.find(',') != std::string::npos || pass.find(',') != std::string::npos)
            return fail("modem_set", "用户名/密码不能包含逗号");
        if (p.is_object() && p.contains("username")) prof["username"] = user;
        if (p.is_object() && p.contains("password")) prof["password"] = pass;
        prof["apn"] = apn;
        std::string serr;
        if (!modemProfileSave(prof, serr)) return fail("modem_set", "保存 APN 配置失败：" + serr);
        if (action == "save") {
            json d;
            d["apn"] = apn;
            d["saved"] = true;
            return okData("modem_set", d);
        }
    }

    if (action == "disconnect") {
        if (idx < 0) return fail("modem_set", "没有 4G 模块");
        CmdOut r = runCmd(std::vector<std::string>{"mmcli", "-m", std::to_string(idx), "--simple-disconnect"}, 20000, 16384);
        if (!r.ran || r.exit_code != 0)
            return fail("modem_set", "断开失败：" + trim(r.err.empty() ? r.out : r.err));
        json d;
        d["modem"] = idx;
        return okData("modem_set", d);
    }
    if (action != "connect") return fail("modem_set", "action 只能是 connect / disconnect / save");
    if (idx < 0) return fail("modem_set", "没有 4G 模块，无法拨号");

    std::string apn = prof.value("apn", std::string());
    std::string user = prof.value("username", std::string());
    std::string pass = prof.value("password", std::string());
    std::string spec = "apn=" + apn;
    if (!user.empty()) spec += ",user=" + user;
    if (!pass.empty()) spec += ",password=" + pass;
    spec += ",ip-type=ipv4";
    CmdOut r = runCmd(std::vector<std::string>{"mmcli", "-m", std::to_string(idx), "--simple-connect=" + spec}, 60000, 16384);
    if (!r.ran || r.exit_code != 0)
        return fail("modem_set", "拨号失败：" + trim(r.err.empty() ? r.out : r.err));
    json d;
    d["modem"] = idx;
    d["apn"] = apn;
    d["text"] = trim(r.out);
    return okData("modem_set", d);
}

static std::string stripAnsi(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if ((unsigned char)s[i] == 0x1b && i + 1 < s.size() && s[i + 1] == '[') {
            i += 2;
            while (i < s.size() && !(s[i] >= '@' && s[i] <= '~')) ++i;
            continue;
        }
        out.push_back(s[i]);
    }
    return out;
}

static std::vector<std::string> bleAdapters() {
    std::vector<std::string> out;
    std::vector<std::string> names = listDir("/sys/class/bluetooth");
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i].rfind("hci", 0) == 0) out.push_back(names[i]);
    }
    return out;
}

static json bleAdapterInfo(const std::string& hci) {
    json a;
    a["hci"] = hci;
    a["address"] = trim(readFile("/sys/class/bluetooth/" + hci + "/address", 32));
    a["powered"] = false;
    a["name"] = "";
    a["discoverable"] = false;
    if (toolExists("hciconfig")) {
        CmdOut r = runCmd(std::vector<std::string>{"hciconfig", hci, "-a"}, 4000, 16384);
        if (r.ran) {
            a["powered"] = r.out.find("UP RUNNING") != std::string::npos;
            std::istringstream is(r.out);
            std::string line;
            while (std::getline(is, line)) {
                std::string t = trim(line);
                if (t.rfind("Name:", 0) == 0) {
                    std::string v = trim(t.substr(5));
                    if (v.size() >= 2 && v[0] == '\'' && v[v.size() - 1] == '\'') v = v.substr(1, v.size() - 2);
                    a["name"] = v;
                }
            }
        }
    }
    if (toolExists("bluetoothctl") && !a["address"].get<std::string>().empty()) {
        CmdOut r = runCmd(std::vector<std::string>{"bluetoothctl", "show", a["address"]}, 5000, 32768);
        if (r.ran) {
            std::string out = stripAnsi(r.out);
            if (out.find("Powered: yes") != std::string::npos) a["powered"] = true;
            if (out.find("Discoverable: yes") != std::string::npos) a["discoverable"] = true;
            std::istringstream is(out);
            std::string line;
            while (std::getline(is, line)) {
                std::string t = trim(line);
                if (a["name"].get<std::string>().empty() && t.rfind("Name:", 0) == 0)
                    a["name"] = trim(t.substr(5));
            }
        }
    }
    return a;
}

json opBle(const json& p) {
    std::string action = getStr(p, "action", 16);
    std::vector<std::string> names = bleAdapters();
    json adapters = json::array();
    for (size_t i = 0; i < names.size(); ++i) adapters.push_back(bleAdapterInfo(names[i]));

    json d;
    d["adapters"] = adapters;
    d["tool"] = toolExists("bluetoothctl") ? "bluetoothctl" : (toolExists("hciconfig") ? "hciconfig" : "");
    if (action != "scan") return okData("ble", d);

    std::string hci = getStr(p, "hci", 32);
    if (hci.empty() && !names.empty()) hci = names[0];
    if (hci.empty()) {
        d["devices"] = json::array();
        d["text"] = "没有蓝牙适配器（/sys/class/bluetooth 为空）";
        return okData("ble", d);
    }
    if (!validPeripheralName(hci)) return fail("ble", "适配器名不合法");
    if (!toolExists("bluetoothctl")) {
        d["devices"] = json::array();
        d["text"] = "没有 bluetoothctl，只能看适配器状态";
        return okData("ble", d);
    }

    CmdOut r = runCmd(std::vector<std::string>{"bluetoothctl", "--timeout", "6", "scan", "on"}, 15000, 131072);
    std::string out = stripAnsi(r.out + r.err);
    json devices = json::array();
    std::map<std::string, size_t> pos;
    std::istringstream is(out);
    std::string line;
    while (std::getline(is, line)) {
        size_t at = line.find("Device ");
        if (at == std::string::npos) continue;
        std::string rest = line.substr(at + 7);
        size_t sp = rest.find(' ');
        std::string addr = sp == std::string::npos ? rest : rest.substr(0, sp);
        if (addr.size() != 17 || addr[2] != ':') continue;
        std::string tail = sp == std::string::npos ? std::string() : trim(rest.substr(sp + 1));
        auto it = pos.find(addr);
        if (it == pos.end()) {
            json dev;
            dev["address"] = addr;
            dev["name"] = "";
            dev["rssi"] = 0;
            devices.push_back(dev);
            pos[addr] = devices.size() - 1;
            it = pos.find(addr);
        }
        if (tail.rfind("RSSI:", 0) == 0 && devices[it->second].contains("rssi"))
            devices[it->second]["rssi"] = atoi(trim(tail.substr(5)).c_str());
        else if (!tail.empty() && tail.rfind("RSSI:", 0) != 0 &&
                 devices[it->second]["name"].get<std::string>().empty())
            devices[it->second]["name"] = tail;
    }
    d["devices"] = devices;
    d["text"] = trim(r.err);
    return okData("ble", d);
}

json opBleSet(const json& p) {
    std::string action = getStr(p, "action", 16);
    if (action != "on" && action != "off") return fail("ble_set", "action 只能是 on / off");
    std::vector<std::string> names = bleAdapters();
    std::string hci = getStr(p, "hci", 32);
    if (hci.empty() && !names.empty()) hci = names[0];
    if (hci.empty()) return fail("ble_set", "没有蓝牙适配器");
    if (!validPeripheralName(hci)) return fail("ble_set", "适配器名不合法");

    CmdOut r;
    if (toolExists("hciconfig")) {
        r = runCmd(std::vector<std::string>{"hciconfig", hci, action == "on" ? "up" : "down"}, 8000, 16384);
    } else if (toolExists("bluetoothctl")) {
        r = runCmd(std::vector<std::string>{"bluetoothctl", "power", action}, 8000, 16384);
    } else {
        return fail("ble_set", "没有 hciconfig / bluetoothctl");
    }
    if (!r.ran || r.exit_code != 0)
        return fail("ble_set", "切换电源失败：" + trim(r.err.empty() ? r.out : r.err));
    json d;
    d["hci"] = hci;
    d["powered"] = action == "on";
    return okData("ble_set", d);
}

// ------------------------------------------------------------------ rtc

json opI2c(const json& p) {
    json d;
    json buses = json::array();
    std::set<std::string> seen;
    std::vector<std::string> devs = listDir("/dev");
    for (size_t i = 0; i < devs.size(); ++i) {
        if (devs[i].rfind("i2c-", 0) != 0) continue;
        std::string num = devs[i].substr(4);
        if (num.empty() || !isdigit((unsigned char)num[0])) continue;
        json b;
        b["bus"] = atoi(num.c_str());
        b["dev"] = "/dev/" + devs[i];
        b["name"] = trim(readFile("/sys/class/i2c-dev/" + devs[i] + "/name", 128));
        if (b["name"].get<std::string>().empty())
            b["name"] = trim(readFile("/sys/bus/i2c/devices/" + devs[i] + "/name", 128));
        buses.push_back(b);
        seen.insert(num);
    }
    // 没建 i2c-dev 节点的适配器也列出来，至少能看出硬件有几条总线
    std::vector<std::string> adapters = listDir("/sys/class/i2c-dev");
    for (size_t i = 0; i < adapters.size(); ++i) {
        if (adapters[i].rfind("i2c-", 0) != 0) continue;
        std::string num = adapters[i].substr(4);
        if (seen.count(num)) continue;
        json b;
        b["bus"] = atoi(num.c_str());
        b["dev"] = std::string();
        b["name"] = trim(readFile("/sys/class/i2c-dev/" + adapters[i] + "/name", 128));
        if (b["name"].get<std::string>().empty()) b["name"] = "i2c-" + num;
        buses.push_back(b);
    }
    d["buses"] = buses;
    d["tool"] = toolExists("i2cdetect");

    long long bus = -1;
    if (p.contains("bus") && !p["bus"].is_null()) {
        if (!getInt(p, "bus", bus) || bus < 0 || bus > 4096)
            return fail("i2c", "bus 需要是 0–4096 的数字");
    }
    if (bus >= 0) {
        if (!toolExists("i2cdetect")) return fail("i2c", "设备没有 i2cdetect（安装 i2c-tools 后可用）");
        CmdOut r = runCmd(std::vector<std::string>{"i2cdetect", "-y", "-r", std::to_string(bus)}, 8000, 16384);
        if (!r.ran) return fail("i2c", r.error.empty() ? "i2cdetect 启动失败" : r.error);
        if (r.exit_code != 0 && trim(r.out).empty()) return cmdFail("i2c", r);
        // 表格行形如 "30: -- -- UU 1e -- ..."：行首是基址，后面 16 格按列递增
        json addrs = json::array();
        std::vector<std::string> lines = splitLines(r.out);
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string ln = lines[i];
            size_t colon = ln.find(':');
            if (colon == std::string::npos || colon < 2) continue;
            std::string head = trim(ln.substr(0, colon));
            if (head.size() != 2 || !isxdigit((unsigned char)head[0]) || !isxdigit((unsigned char)head[1]))
                continue;
            int base = (int)strtol(head.c_str(), NULL, 16);
            std::vector<std::string> cells = splitWs(ln.substr(colon + 1));
            for (size_t c = 0; c < cells.size() && c < 16; ++c) {
                if (cells[c] == "--") continue;
                int addr = base + (int)c;
                char hex[8];
                snprintf(hex, sizeof hex, "%02x", addr);
                json a;
                a["addr"] = addr;
                a["hex"] = std::string(hex);
                a["busy"] = cells[c] == "UU";
                addrs.push_back(a);
            }
        }
        d["scanned_bus"] = bus;
        d["addresses"] = addrs;
        if (r.truncated) d["truncated"] = true;
    }
    return okData("i2c", d);
}

json opSpi() {
    json d;
    json devs = json::array();
    std::vector<std::string> names = listDir("/sys/class/spidev");
    for (size_t i = 0; i < names.size(); ++i) {
        if (names[i].rfind("spidev", 0) != 0) continue;
        std::string rest = names[i].substr(6);
        size_t dot = rest.find('.');
        json s;
        s["node"] = "/dev/" + names[i];
        s["bus"] = atoi(rest.c_str());
        s["cs"] = dot == std::string::npos ? -1 : atoi(rest.c_str() + dot + 1);
        s["modalias"] = trim(readFile("/sys/class/spidev/" + names[i] + "/modalias", 128));
        devs.push_back(s);
    }
    d["devices"] = devs;
    json masters = json::array();
    names = listDir("/sys/class/spi_master");
    for (size_t i = 0; i < names.size(); ++i) {
        json m;
        m["name"] = names[i];
        m["modalias"] = trim(readFile("/sys/class/spi_master/" + names[i] + "/modalias", 128));
        masters.push_back(m);
    }
    d["masters"] = masters;
    return okData("spi", d);
}


