#include "ftl.h"

#include <iostream>

FTL::FTL(FlashCore& core, const FlashConfig& cfg) : core_(core), cfg_(cfg), queue_(), map_() {}

uint32_t FTL::map_lba(uint32_t lba) {
    // 最小可用映射策略：逻辑页号对总页数取模。
    auto it = map_.find(lba);
    if (it != map_.end()) return it->second;
    uint32_t page = lba % cfg_.total_pages;
    uint32_t addr = page * cfg_.page_size;
    map_[lba] = addr;
    return addr;
}

void FTL::submit(EventType type, uint32_t addr, uint8_t* buf, int len) {
    // event.start 使用当前 core 时间，方便日志/调试保留事件提交时刻。
    queue_.push(FlashEvent(type, addr, core_.get_time(), &cfg_, buf, len));
}

void FTL::submit_lba(EventType type, uint32_t lba, uint8_t* buf, int len) {
    submit(type, map_lba(lba), buf, len);
}

void FTL::wait(double us) {
    // WAIT 是仿真辅助事件，不是真实 W25Q 指令。
    queue_.push(FlashEvent(WAIT, 0, core_.get_time(), &cfg_, nullptr, 0, us));
}

void FTL::run() {
    std::cout << "\n=== Run Simulation ===\n";
    while (!queue_.empty()) {
        // FIFO 执行：测试中提交的命令顺序就是设备看到的顺序。
        FlashEvent event = queue_.front();
        queue_.pop();
        core_.execute(event);
    }
    std::cout << "Done. Time: " << static_cast<long long>(core_.get_time() + 0.5) << " us\n";
}
