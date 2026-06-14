#ifndef FLASH_HARDWARE_H
#define FLASH_HARDWARE_H

#include "config_parser.h"

#include <cstdint>
#include <vector>

// 页级元数据。真实数据存在 FlashCore 管理的 storage_w25q.bin 中；
// Page 只记录该页是否仍是擦除态以及被 program 的次数。
enum PageStatus {
    FREE,
    VALID
};

struct Page {
    PageStatus status;
    uint32_t program_count;

    Page();
};

// FlashChip 的粗粒度硬件状态。寄存器级状态由 FlashCore 维护。
enum ChipState {
    STATE_IDLE,
    STATE_ACTIVE,
    STATE_BUSY,
    STATE_DEEP_POWER_DOWN
};

// W25Q32JVSSIQ 阵列元数据模型。
//
// 注意：这里不保存主阵列字节，真正的非易失数据在 storage 文件中。
// 这个结构体更像“硬件外壳”，给 FTL/测试观察页状态、busy 和当前时间。
struct FlashChip {
    FlashConfig cfg;
    std::vector<Page> pages;
    ChipState state;
    bool busy;
    double current_time;

    explicit FlashChip(const FlashConfig& config);

    // 将字节地址转换为 page index。越界会抛异常。
    uint32_t page_index(uint32_t addr) const;

    // 通过字节地址获取所属页元数据。
    Page& page_for_addr(uint32_t addr);
    const Page& page_for_addr(uint32_t addr) const;
};

#endif
