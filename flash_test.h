#ifndef FLASH_TEST_H
#define FLASH_TEST_H

#include "ftl.h"

// 内置端到端行为测试。
// 覆盖 JEDEC ID、tPUW、WEL/WIP、页编程、二次编程、Quad 读写、
// 独立锁保护、Security Register 和 Deep Power-Down。
bool flash_test_run(FTL& ftl, FlashCore& core, const FlashConfig& cfg);

#endif
