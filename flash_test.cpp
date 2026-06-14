#include "flash_test.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <vector>

namespace {

// 根据 USE_MAX_TIME 选择典型值或最大值，避免测试主体重复判断。
double tpp(const FlashConfig& cfg) {
    return cfg.use_max_time ? cfg.t_pp_max_us : cfg.t_pp_us;
}

double tse(const FlashConfig& cfg) {
    return cfg.use_max_time ? cfg.t_se_max_us : cfg.t_se_us;
}

double tw(const FlashConfig& cfg) {
    return cfg.use_max_time ? cfg.t_w_max_us : cfg.t_w_us;
}

// 以十六进制打印读回数据，便于人工查看。
void print_bytes(const char* title, const uint8_t* data, int len) {
    std::cout << title << ":\n";
    for (int i = 0; i < len; ++i) {
        std::printf("%02X ", data[i]);
        if ((i + 1) % 16 == 0) std::printf("\n");
    }
    if (len % 16 != 0) std::printf("\n");
}

// 判断一段数据是否全等于期望值。
bool all_equal(const uint8_t* data, int len, uint8_t value) {
    for (int i = 0; i < len; ++i) {
        if (data[i] != value) return false;
    }
    return true;
}

} // namespace

bool flash_test_run(FTL& ftl, FlashCore& core, const FlashConfig& cfg) {
    (void)core;
    // 选择几组地址覆盖普通读写、Quad 读写、独立锁和 Security Register。
    const uint32_t addr = 0x001200;
    const uint32_t quad_addr = 0x002000;
    const uint32_t lock_addr = 0x030000;
    const uint32_t security1 = 0x001000;

    uint8_t jedec[3] = {0};
    uint8_t status1_busy = 0;
    uint8_t status1_ready = 0;
    uint8_t status2 = 0;
    uint8_t status3 = 0;
    uint8_t sr3_wps = 0x64;
    uint8_t lock_before = 0;
    uint8_t lock_after = 0xFF;
    uint8_t status_after_dpd = 0xFF;
    std::vector<uint8_t> write_page(cfg.page_size, 0xAA);
    std::vector<uint8_t> read_page(cfg.page_size, 0x00);
    uint8_t rewrite[16];
    uint8_t reread[16];
    uint8_t quad_write[32];
    uint8_t quad_read[32];
    uint8_t locked_write[16];
    uint8_t locked_read[16];
    uint8_t unlocked_read[16];
    uint8_t security_write[4] = {0xA5, 0x5A, 0x0F, 0xF0};
    uint8_t security_read[4] = {0};

    std::memset(rewrite, 0xF0, sizeof(rewrite));
    std::memset(reread, 0x00, sizeof(reread));
    std::memset(quad_write, 0x3C, sizeof(quad_write));
    std::memset(quad_read, 0x00, sizeof(quad_read));
    std::memset(locked_write, 0x11, sizeof(locked_write));
    std::memset(locked_read, 0x00, sizeof(locked_read));
    std::memset(unlocked_read, 0x00, sizeof(unlocked_read));

    std::cout << "Test Addr 0x" << std::hex << addr << std::dec << "\n";

    // 1. 读取 JEDEC ID 和默认 SR2。W25Q32JVSSIQ 默认 QE=1。
    ftl.submit(READ_JEDEC_ID, 0, jedec, sizeof(jedec));
    ftl.submit(READ_STATUS_2, 0, &status2, 1);
    ftl.wait(cfg.t_puw_us);

    // 2. 等待 tPUW 后执行 WREN + Sector Erase，并检查 busy/ready。
    ftl.submit(WRITE_ENABLE);
    ftl.submit(SECTOR_ERASE, addr);
    ftl.submit(READ_STATUS_1, 0, &status1_busy, 1);
    ftl.wait(tse(cfg));
    ftl.submit(READ_STATUS_1, 0, &status1_ready, 1);

    // 3. Page Program + Read。
    ftl.submit(WRITE_ENABLE);
    ftl.submit(PAGE_PROGRAM, addr, write_page.data(), static_cast<int>(write_page.size()));
    ftl.wait(tpp(cfg));
    ftl.submit(READ_DATA, addr, read_page.data(), static_cast<int>(read_page.size()));

    // 4. 不擦除直接二次编程，验证 NOR old & new 语义。
    ftl.submit(WRITE_ENABLE);
    ftl.submit(PAGE_PROGRAM, addr, rewrite, sizeof(rewrite));
    ftl.wait(tpp(cfg));
    ftl.submit(FAST_READ, addr, reread, sizeof(reread));

    // 5. Quad Page Program + Quad Read。
    ftl.submit(WRITE_ENABLE);
    ftl.submit(SECTOR_ERASE, quad_addr);
    ftl.wait(tse(cfg));
    // 6. 开启 SR3.WPS 独立锁，验证默认锁定、解锁后可擦写。
    ftl.submit(WRITE_ENABLE);
    ftl.submit(QUAD_PAGE_PROGRAM, quad_addr, quad_write, sizeof(quad_write));
    ftl.wait(tpp(cfg));
    ftl.submit(QUAD_OUTPUT_FAST_READ, quad_addr, quad_read, sizeof(quad_read));

    // 7. Security Register 擦除、编程和读取。
    ftl.submit(WRITE_ENABLE);
    ftl.submit(WRITE_STATUS_3, 0, &sr3_wps, 1);
    ftl.wait(tw(cfg));
    ftl.submit(READ_STATUS_3, 0, &status3, 1);
    ftl.submit(READ_BLOCK_LOCK, lock_addr, &lock_before, 1);
    ftl.submit(WRITE_ENABLE);
    ftl.submit(PAGE_PROGRAM, lock_addr, locked_write, sizeof(locked_write));
    ftl.wait(tpp(cfg));
    ftl.submit(READ_DATA, lock_addr, locked_read, sizeof(locked_read));
    ftl.submit(WRITE_ENABLE);
    ftl.submit(INDIVIDUAL_BLOCK_UNLOCK, lock_addr);
    ftl.submit(READ_BLOCK_LOCK, lock_addr, &lock_after, 1);
    ftl.submit(WRITE_ENABLE);
    ftl.submit(SECTOR_ERASE, lock_addr);
    ftl.wait(tse(cfg));
    ftl.submit(WRITE_ENABLE);
    ftl.submit(PAGE_PROGRAM, lock_addr, locked_write, sizeof(locked_write));
    ftl.wait(tpp(cfg));
    ftl.submit(READ_DATA, lock_addr, unlocked_read, sizeof(unlocked_read));

    ftl.submit(WRITE_ENABLE);
    ftl.submit(ERASE_SECURITY_REGISTER, security1);
    ftl.wait(tse(cfg));
    ftl.submit(WRITE_ENABLE);
    ftl.submit(PROGRAM_SECURITY_REGISTER, security1, security_write, sizeof(security_write));
    ftl.wait(tpp(cfg));
    ftl.submit(READ_SECURITY_REGISTER, security1, security_read, sizeof(security_read));

    // 8. Deep Power-Down 中普通写使能被忽略，Release 后状态可读。
    ftl.submit(DEEP_POWER_DOWN_CMD);
    ftl.submit(WRITE_ENABLE);
    ftl.submit(RELEASE_POWER_DOWN);
    ftl.submit(READ_STATUS_1, 0, &status_after_dpd, 1);

    ftl.run();

    // 零依赖断言：全部通过才返回 true。
    bool ok = true;
    ok = ok && jedec[0] == 0xEF && jedec[1] == 0x40 && jedec[2] == 0x16;
    ok = ok && ((status1_busy & 0x01) != 0);
    ok = ok && ((status1_ready & 0x03) == 0);
    ok = ok && all_equal(read_page.data(), static_cast<int>(read_page.size()), 0xAA);
    ok = ok && all_equal(reread, sizeof(reread), static_cast<uint8_t>(0xAA & 0xF0));
    ok = ok && ((status2 & 0x02) != 0);
    ok = ok && all_equal(quad_read, sizeof(quad_read), 0x3C);
    ok = ok && ((status3 & 0x04) != 0);
    ok = ok && ((lock_before & 0x01) != 0);
    ok = ok && all_equal(locked_read, sizeof(locked_read), 0xFF);
    ok = ok && ((lock_after & 0x01) == 0);
    ok = ok && all_equal(unlocked_read, sizeof(unlocked_read), 0x11);
    ok = ok && std::equal(security_write, security_write + sizeof(security_write), security_read);
    ok = ok && ((status_after_dpd & 0x02) == 0);

    print_bytes("[数据] JEDEC ID校验内容", jedec, sizeof(jedec));
    print_bytes("[数据] 二次编程读取内容", reread, sizeof(reread));
    print_bytes("[数据] Quad读取校验内容", quad_read, sizeof(quad_read));
    print_bytes("[数据] 独立锁保护读取内容", locked_read, sizeof(locked_read));
    print_bytes("[数据] 独立锁解锁后读取内容", unlocked_read, sizeof(unlocked_read));
    print_bytes("[数据] Security Register 1校验内容", security_read, sizeof(security_read));
    std::cout << "[状态] busy=0x" << std::hex << static_cast<int>(status1_busy)
              << " ready=0x" << static_cast<int>(status1_ready)
              << " sr2=0x" << static_cast<int>(status2)
              << " sr3=0x" << static_cast<int>(status3)
              << " lock_before=0x" << static_cast<int>(lock_before)
              << " lock_after=0x" << static_cast<int>(lock_after)
              << " after_dpd=0x" << static_cast<int>(status_after_dpd)
              << std::dec << "\n";
    std::cout << "Test Result: " << (ok ? "PASS" : "FAIL") << "\n";
    return ok;
}
