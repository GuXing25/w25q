#include "config_parser.h"
#include "flash_core.h"
#include "flash_hardware.h"
#include "flash_test.h"
#include "ftl.h"

#include <fstream>
#include <iostream>

int main() {
    // 程序入口保持简单：读取配置，构造芯片元数据、行为核心和 FTL，
    // 然后运行 flash_test.cpp 中的端到端行为测试。
    const std::string config_file = "w25q.conf";
    FlashConfig cfg = load_config(config_file);
    print_config(cfg, config_file);

    FlashChip chip(cfg);
    FlashCore core(chip, cfg);
    FTL ftl(core, cfg);

    bool ok = flash_test_run(ftl, core, cfg);

    // 确认主阵列镜像文件已经创建。
    std::ifstream storage(cfg.storage_file.c_str(), std::ios::binary);
    if (storage) {
        std::cout << "[OK] " << cfg.storage_file << " created!\n";
    }
    return ok ? 0 : 1;
}
