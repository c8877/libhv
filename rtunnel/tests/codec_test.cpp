// RTNP 编解码单测：对照设计文档 §8.6 的十六进制样例。
#include <stdio.h>
#include <string.h>

#include "rtnp/codec.hpp"
#include "cpputil/json.hpp"

static int failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL %s\n", msg); ++failures; } \
    else { printf("PASS %s\n", msg); } \
} while (0)

int main(void) {
    // 1) payload 编码：OPEN(devid="PILE-000123", port=22)
    rtnp::Writer w;
    w.str("PILE-000123");
    w.u16(22);
    const uint8_t expect_payload[] = {
        0x00, 0x0B, 'P', 'I', 'L', 'E', '-', '0', '0', '0', '1', '2', '3', 0x00, 0x16
    };
    CHECK(w.len == sizeof(expect_payload), "payload 长度 = 15");
    CHECK(memcmp(w.data, expect_payload, sizeof(expect_payload)) == 0, "payload 字节与设计样例一致");

    // 2) 整帧解析：header + payload
    const uint8_t frame[] = {
        0x52, 0x54, 0x4E, 0x50, 0x01, 0x10, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x07, 0x00, 0x0F, 0x00, 0x00,
        0x00, 0x0B, 'P', 'I', 'L', 'E', '-', '0', '0', '0', '1', '2', '3', 0x00, 0x16
    };

    rtnp::Decoder dec;
    rtnp::Frame f;
    // 分片喂入：前 5 字节应“数据不足”
    dec.append(frame, 5);
    CHECK(dec.next(f) == 0, "半帧时返回 0（数据不足）");
    dec.append(frame + 5, sizeof(frame) - 5);
    int rc = dec.next(f);
    CHECK(rc == 1, "补全后解析出一帧");
    CHECK(f.type == rtnp::OPEN, "type = OPEN(0x10)");
    CHECK(f.sid == 7, "stream_id = 7");
    CHECK(f.len == 15, "length = 15");
    CHECK(f.payload && memcmp(f.payload, expect_payload, sizeof(expect_payload)) == 0,
          "payload 内容正确");

    // 3) 非法 magic
    const uint8_t bad[] = { 'X', 'T', 'N', 'P', 1, 0x10, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0 };
    rtnp::Decoder dec2;
    dec2.append(bad, sizeof(bad));
    CHECK(dec2.next(f) == -1, "magic 错误返回 -1");

    // 4) reserved 非 0
    uint8_t bad2[sizeof(frame)];
    memcpy(bad2, frame, sizeof(frame));
    bad2[15] = 1;
    rtnp::Decoder dec3;
    dec3.append(bad2, sizeof(bad2));
    CHECK(dec3.next(f) == -1, "reserved != 0 返回 -1");

    // 5) OTA_APPLY payload 往返（JSON：path/version/size/sha256）
    {
        rtnp::Writer ow;
        ow.str("{\"path\":\"/opt/data/files/rtunnel-agent\",\"version\":\"1.3.307\","
               "\"size\":346104,\"sha256\":\"0123456789abcdef0123456789abcdef"
               "0123456789abcdef0123456789abcdef\"}");
        rtnp::Reader orr(ow.data, ow.len);
        std::string js = orr.strBytes();
        auto oj = nlohmann::json::parse(js, nullptr, false);
        CHECK(!oj.is_discarded(), "OTA_APPLY JSON 可解析");
        CHECK(oj.value("version", "") == "1.3.307", "OTA version 往返");
        CHECK(oj.value("size", 0ULL) == 346104, "OTA size 往返");
        CHECK(oj.value("sha256", "").size() == 64, "OTA sha 往返");
        CHECK(rtnp::OTA_APPLY == 0x30 && rtnp::OTA_APPLY_ACK == 0x31, "OTA 帧编号固定");
    }

    // 6) 共享帧头编解码：管理面代理与 codec 用同一份布局
    {
        uint8_t h[rtnp::HEADER_SIZE];
        rtnp::encodeHeader(h, rtnp::DATA, 0x1234, 0x01020304u, 300);
        CHECK(memcmp(h, "RTNP", 4) == 0, "encodeHeader 写 magic");
        CHECK(h[4] == rtnp::VERSION && h[5] == rtnp::DATA, "encodeHeader 写 version/type");
        uint8_t type = 0;
        uint16_t flags = 0, len = 0;
        uint32_t sid = 0;
        CHECK(rtnp::decodeHeader(h, type, flags, sid, len), "decodeHeader 接受自己写的帧头");
        CHECK(type == rtnp::DATA && flags == 0x1234 && sid == 0x01020304u && len == 300,
              "帧头字段往返一致");

        uint8_t bad[rtnp::HEADER_SIZE];
        memcpy(bad, h, sizeof(bad));
        bad[0] = 'X';
        CHECK(!rtnp::decodeHeader(bad, type, flags, sid, len), "magic 不对被拒");
        memcpy(bad, h, sizeof(bad));
        bad[4] = (uint8_t)(rtnp::VERSION + 1);
        CHECK(!rtnp::decodeHeader(bad, type, flags, sid, len), "版本不对被拒");
        memcpy(bad, h, sizeof(bad));
        bad[12] = 0xFF;
        bad[13] = 0xFF;
        CHECK(!rtnp::decodeHeader(bad, type, flags, sid, len), "payload 超上限被拒");
    }

    printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
