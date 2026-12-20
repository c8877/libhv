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
