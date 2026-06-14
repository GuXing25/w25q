#ifndef FLASH_EVENT_H
#define FLASH_EVENT_H

#include "config_parser.h"

#include <cstdint>
#include <vector>

// FlashEvent 表示上层控制器提交给 FlashCore 的一条“命令级事件”。
// 枚举项尽量对应 W25Q32JVSSIQ 数据手册中的软件可见指令。
enum EventType {
    // 写使能锁存器和写禁止。
    WRITE_ENABLE,
    WRITE_DISABLE,

    // 三个状态寄存器 SR1/SR2/SR3 的读写，以及易失性状态寄存器写使能。
    READ_STATUS_1,
    READ_STATUS_2,
    READ_STATUS_3,
    WRITE_STATUS_1,
    WRITE_STATUS_2,
    WRITE_STATUS_3,
    WRITE_ENABLE_VOLATILE_STATUS,

    // 普通/快速/Dual/Quad 读命令和 burst-wrap 设置。
    READ_DATA,
    FAST_READ,
    DUAL_OUTPUT_FAST_READ,
    DUAL_IO_FAST_READ,
    QUAD_OUTPUT_FAST_READ,
    QUAD_IO_FAST_READ,
    QUAD_IO_WORD_FAST_READ,
    SET_BURST_WITH_WRAP,

    // 主阵列 program/erase 和 suspend/resume。
    PAGE_PROGRAM,
    QUAD_PAGE_PROGRAM,
    FAST_PAGE_PROGRAM,
    SECTOR_ERASE,
    BLOCK_ERASE_32K,
    BLOCK_ERASE_64K,
    CHIP_ERASE,
    PROGRAM_ERASE_SUSPEND,
    PROGRAM_ERASE_RESUME,

    // Deep Power-Down、Release、各种 ID 读取。
    DEEP_POWER_DOWN_CMD,
    RELEASE_POWER_DOWN,
    READ_DEVICE_ID,
    READ_MANUFACTURER_DEVICE_ID,
    READ_MANUFACTURER_DEVICE_ID_DUAL,
    READ_MANUFACTURER_DEVICE_ID_QUAD,
    READ_JEDEC_ID,
    READ_UNIQUE_ID,

    // Security Register、SFDP、独立块/扇区锁。
    READ_SECURITY_REGISTER,
    ERASE_SECURITY_REGISTER,
    PROGRAM_SECURITY_REGISTER,
    READ_SFDP,
    READ_BLOCK_LOCK,
    INDIVIDUAL_BLOCK_LOCK,
    INDIVIDUAL_BLOCK_UNLOCK,
    GLOBAL_BLOCK_LOCK,
    GLOBAL_BLOCK_UNLOCK,

    ENABLE_RESET,
    RESET_DEVICE,
    WAIT
};

// 兼容更简单 Flash 项目的别名，方便复用旧测试代码。
static const EventType READ = READ_DATA;
static const EventType WRITE = PAGE_PROGRAM;
static const EventType ERASE = SECTOR_ERASE;

// 一条命令事件。
//
// - 对读命令，buf 是外部输出缓冲区，FlashCore 会写入读回数据。
// - 对写/编程/写状态等命令，构造函数会复制输入 payload，避免 FTL
//   队列中的事件依赖调用者栈上 buffer 的生命周期。
// - WAIT 是仿真辅助事件，用于推进时间，不对应真实 SPI 指令。
class FlashEvent {
public:
    FlashEvent(EventType type = WAIT,
               uint32_t addr = 0,
               double start = 0.0,
               const FlashConfig* cfg = nullptr,
               uint8_t* buf = nullptr,
               int len = 0,
               double wait_us = 0.0);

    // 事件基本属性。duration/end 是粗略估计值，真正的 WIP/busy
    // 状态推进由 FlashCore::start_pending()/advance_time() 负责。
    EventType getType() const { return type_; }
    uint32_t getAddr() const { return addr_; }
    double getStart() const { return start_; }
    double getDuration() const { return duration_; }
    double getEnd() const { return end_; }
    double getWaitUs() const { return wait_us_; }
    int getLen() const { return len_; }

    // 获取事件数据缓冲区。若事件拥有 payload，则返回内部副本；
    // 否则返回外部读缓冲区。
    uint8_t* getBuf();
    const uint8_t* getBuf() const;
    const std::vector<uint8_t>& ownedData() const { return owned_data_; }

    // 返回事件名称，主要用于日志输出。
    static const char* name(EventType type);

private:
    EventType type_;
    uint32_t addr_;
    double start_;
    double duration_;
    double end_;
    double wait_us_;
    uint8_t* external_buf_;
    int len_;
    std::vector<uint8_t> owned_data_;

    // 判断该命令是否需要复制输入数据。
    static bool owns_payload(EventType type);

    // 保留旧接口语义的耗时估算；核心仿真会进一步细分总线时间和内部时间。
    static double estimate_duration(EventType type, const FlashConfig* cfg, int len, double wait_us);
};

#endif
