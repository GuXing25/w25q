#ifndef FTL_H
#define FTL_H

#include "flash_core.h"
#include "flash_event.h"

#include <queue>
#include <unordered_map>

// 简单的控制器/FTL 外观层。
//
// W25Q32JVSSIQ 是字节寻址 NOR Flash，所以 submit() 直接接收字节地址。
// submit_lba() 只是为了兼容其它项目，把 LBA 映射到 page_size 对齐地址。
// 当前实现不做 wear leveling / garbage collection。
class FTL {
public:
    FTL(FlashCore& core, const FlashConfig& cfg);

    // 固定取模映射：LBA -> 物理页起始字节地址。
    uint32_t map_lba(uint32_t lba);

    // 提交一条命令事件。写类事件会在 FlashEvent 内复制 payload。
    void submit(EventType type, uint32_t addr = 0, uint8_t* buf = nullptr, int len = 0);

    // 逻辑页接口，内部转换为字节地址后调用 submit()。
    void submit_lba(EventType type, uint32_t lba, uint8_t* buf = nullptr, int len = 0);

    // 插入等待事件，用于推进 WIP/pending 操作。
    void wait(double us);

    // FIFO 顺序执行所有事件。
    void run();

private:
    FlashCore& core_;
    const FlashConfig& cfg_;
    std::queue<FlashEvent> queue_;
    std::unordered_map<uint32_t, uint32_t> map_;
};

#endif
