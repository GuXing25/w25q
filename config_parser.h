#ifndef CONFIG_PARSER_H
#define CONFIG_PARSER_H

#include <cstddef>
#include <cstdint>
#include <string>

// W25Q32JVSSIQ 32Mbit SPI NOR 模型配置。
//
// 这个结构体保存“芯片参数 + 仿真开关”。FlashCore 不直接写死容量和
// 时序，而是通过 FlashConfig 获取，因此后续要替换成 W25Q64/W25Q128
// 之类的同族芯片时，优先修改配置文件和这里的默认值。
//
// Units:
// - sizes are bytes unless otherwise noted
// - frequencies are MHz
// - timing values are microseconds
struct FlashConfig {
    // 芯片名称与后端阵列镜像文件。storage_file 用来保存主阵列字节。
    std::string chip_name;
    std::string storage_file;

    // NOR Flash 几何参数。W25Q32JVSSIQ 默认 4MiB / 256B page /
    // 4KiB sector / 32KiB block / 64KiB block。
    uint32_t page_size;
    uint32_t sector_size;
    uint32_t block32_size;
    uint32_t block64_size;
    uint32_t memory_size;

    uint32_t total_pages;
    uint32_t sector_count;
    uint32_t block32_count;
    uint32_t block64_count;

    // SPI 总线频率和片选恢复时间。单位 MHz 与 us 搭配使用：
    // 1 MHz = 1 cycle/us，所以 clocks / MHz 可以直接得到 us。
    double f_c_mhz;
    double f_r_mhz;
    double t_shsl_us;
    double t_vsl_us;
    double t_puw_us;
    double t_dp_us;
    double t_res1_us;
    double t_res2_us;
    double t_sus_us;
    double t_reset_us;

    // 内部自定时操作时间。typ/max 两套值都保留，通过 use_max_time 选择。
    double t_w_us;
    double t_w_max_us;
    double t_bp1_us;
    double t_bp1_max_us;
    double t_bp2_us;
    double t_bp2_max_us;
    double t_pp_us;
    double t_pp_max_us;
    double t_se_us;
    double t_se_max_us;
    double t_be32_us;
    double t_be32_max_us;
    double t_be64_us;
    double t_be64_max_us;
    double t_ce_us;
    double t_ce_max_us;

    // 仿真策略：
    // use_max_time: 使用最大时序而不是典型时序。
    // auto_complete: 启动 program/erase 后立刻推进到完成时间。
    // wrap_address: 地址超过容量时是否回绕。
    // reset_storage_on_start: 启动时是否重建全 0xFF 的阵列镜像。
    int use_max_time;
    int auto_complete;
    int wrap_address;
    int reset_storage_on_start;

    FlashConfig();

    // 根据基础几何推导页数、扇区数、块数，并检查配置是否对齐。
    void derive();

    // 返回主阵列总大小，供文件创建和边界检查使用。
    std::size_t total_size() const;
};

// 读取 key/value 配置文件；文件缺失时返回内置默认配置。
FlashConfig load_config(const std::string& filename);

// 打印当前配置，方便确认仿真是否按预期参数运行。
void print_config(const FlashConfig& cfg, const std::string& filename);

#endif
