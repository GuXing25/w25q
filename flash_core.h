#ifndef FLASH_CORE_H
#define FLASH_CORE_H

#include "flash_event.h"
#include "flash_hardware.h"

#include <array>
#include <fstream>
#include <utility>
#include <vector>

// 尚未完成的内部自定时操作。
//
// W25Q 的 program/erase/write-status 命令分两段：
// 1. SPI 总线阶段：主机发送 opcode/address/data。
// 2. 芯片内部执行阶段：WIP=1，直到 complete_time 才真正改写阵列或寄存器。
//
// PendingOperation 保存第二阶段所需的上下文。WAIT 或状态轮询会推进时间，
// complete_pending_if_ready() 会在到期后调用 apply_* 完成实际修改。
struct PendingOperation {
    bool active;
    bool suspended;
    EventType type;
    uint32_t addr;
    uint32_t size;
    uint8_t status_value;
    int status_index;
    int security_index;
    double complete_time;
    double remaining_time;
    std::vector<uint8_t> data;
    std::vector<uint8_t> valid;

    PendingOperation();
};

// W25Q32JVSSIQ 的命令级行为核心。
//
// 这个类模拟软件可观察行为：状态寄存器、WEL/WIP/SUS、读写擦、
// 安全寄存器、保护区域、独立锁、上电写禁止窗口、Deep Power-Down 和 Reset。
// 它不是逐 SCLK 的 SPI 波形模型，而是以 FlashEvent 为输入的命令模型。
class FlashCore {
public:
    FlashCore(FlashChip& chip, const FlashConfig& cfg);
    ~FlashCore();

    // 统一命令入口：检查全局状态后分派到 execute_* 函数。
    void execute(FlashEvent& event);

    // 当前仿真时间，单位 us。
    double get_time() const { return now_us_; }

    // WIP=1 时认为芯片 busy。
    bool is_busy() const { return is_wip(); }

    // 暴露状态寄存器快照，方便测试或上层控制器观察。
    uint8_t status1() const { return sr1_; }
    uint8_t status2() const { return sr2_; }
    uint8_t status3() const { return sr3_; }

    // 外部 /WP 引脚电平，low=true 表示 /WP 被拉低。
    void set_write_protect(bool low) { wp_low_ = low; }

private:
    typedef std::pair<uint32_t, uint32_t> Range;

    FlashChip& chip_;
    FlashConfig cfg_;

    // 主阵列后端文件。擦除态为 0xFF，program 使用 old & new。
    std::fstream storage_;
    double now_us_;

    // W25Q 的三个状态寄存器。
    uint8_t sr1_;
    uint8_t sr2_;
    uint8_t sr3_;
    bool volatile_status_enable_;
    bool reset_enable_;
    bool deep_power_down_;
    bool wp_low_;

    // Set Burst with Wrap 指令保存的 wrap 配置。
    uint8_t wrap_bits_;

    // 内部自定时操作与三个 256B Security Register。
    PendingOperation pending_;
    std::array<std::vector<uint8_t>, 3> security_;
    std::array<uint8_t, 8> unique_id_;

    // WPS=1 时使用的独立 block/sector 锁。1=锁定，0=解锁。
    std::vector<uint8_t> individual_locks_;

    // SR1 位定义。
    static const uint8_t SR1_WIP = 0x01;
    static const uint8_t SR1_WEL = 0x02;
    static const uint8_t SR1_BP_MASK = 0x1C;
    static const uint8_t SR1_TB = 0x20;
    static const uint8_t SR1_SEC = 0x40;
    static const uint8_t SR1_SRP = 0x80;

    // SR2 位定义。
    static const uint8_t SR2_SRL = 0x01;
    static const uint8_t SR2_QE = 0x02;
    static const uint8_t SR2_LB1 = 0x08;
    static const uint8_t SR2_LB2 = 0x10;
    static const uint8_t SR2_LB3 = 0x20;
    static const uint8_t SR2_CMP = 0x40;
    static const uint8_t SR2_SUS = 0x80;

    // SR3 位定义。
    static const uint8_t SR3_WPS = 0x04;
    static const uint8_t SR3_DRV_MASK = 0x60;

    // 后端存储文件处理。
    void init_storage();
    void recreate_storage();
    void load_page_status();

    // 地址与范围工具。
    uint32_t normalize_addr(uint32_t addr) const;
    uint32_t align_down(uint32_t addr, uint32_t size) const;
    bool range_valid(uint32_t addr, uint32_t len) const;
    bool range_overlaps(uint32_t a, uint32_t len, const Range& r) const;

    // 保护机制。protected_ranges() 对应 SEC/TB/BP/CMP 保护；
    // individual_* 对应 SR3.WPS=1 后的独立锁保护。
    std::vector<Range> protected_ranges() const;
    bool is_range_protected(uint32_t addr, uint32_t len) const;
    int individual_lock_index(uint32_t addr) const;
    bool is_individual_range_locked(uint32_t addr, uint32_t len) const;
    void reset_individual_locks();
    bool status_register_locked() const;

    // 上电 tPUW 窗口内，写使能、写、擦除和写状态寄存器应被忽略。
    bool write_allowed_after_power_up(const char* op) const;

    // 状态寄存器位访问。
    bool is_wip() const;
    bool is_wel() const;
    bool qe_enabled() const;
    void set_wip(bool value);
    void set_wel(bool value);
    void set_sus(EventType type, bool value);

    // 统一推进仿真时间，并在推进后检查 pending 是否到期。
    void advance_time(double us);

    // 总线时间和内部自定时时间估算。
    double clocks_to_us(double clocks, double freq_mhz) const;
    double read_bus_time(EventType type, uint32_t len) const;
    double program_bus_time(EventType type, uint32_t len) const;
    double internal_time(EventType type, uint32_t len) const;

    // 读路径：主阵列、ID、SFDP、Security Register、状态寄存器。
    void fill_read_buffer(uint8_t* buf, int len, uint32_t addr, EventType type);
    void fill_repeating(uint8_t* buf, int len, uint8_t value);
    void read_status(FlashEvent& event, uint8_t value);
    void read_id(FlashEvent& event, bool dual_or_quad);
    void read_jedec(FlashEvent& event);
    void read_unique_id(FlashEvent& event);
    void read_sfdp(FlashEvent& event);
    void read_security(FlashEvent& event);

    // 命令前置条件和 pending 状态机。
    bool require_wel(const char* op);
    bool require_qe(const char* op);
    void start_pending(EventType type,
                       uint32_t addr,
                       uint32_t size,
                       const std::vector<uint8_t>& data,
                       const std::vector<uint8_t>& valid,
                       double internal_us,
                       int status_index = -1,
                       uint8_t status_value = 0,
                       int security_index = -1);
    void complete_pending_if_ready();
    void complete_pending_operation();
    void apply_program();
    void apply_erase(uint32_t addr, uint32_t size);
    void apply_write_status();
    void apply_security_program();
    void apply_security_erase();

    // Security Register 地址译码和锁定位判断。
    int decode_security_index(uint32_t addr) const;
    bool security_locked(int index) const;

    // Reset 只清易失状态，不擦主阵列和 Security Register 内容。
    void reset_device(bool from_command);

    // 具体命令实现。execute() 负责总分派，这些函数负责各自命令语义。
    void execute_write_enable();
    void execute_write_disable();
    void execute_write_status(FlashEvent& event, int index);
    void execute_set_burst_with_wrap(FlashEvent& event);
    void execute_read(FlashEvent& event);
    void execute_program(FlashEvent& event);
    void execute_erase(FlashEvent& event);
    void execute_suspend();
    void execute_resume();
    void execute_deep_power_down();
    void execute_release_power_down(FlashEvent& event);
    void execute_block_lock(FlashEvent& event, bool locked);
    void execute_global_block_lock(bool locked);
    void execute_read_block_lock(FlashEvent& event);
    void execute_enable_reset();
    void execute_reset();
    void execute_wait(FlashEvent& event);
};

#endif
