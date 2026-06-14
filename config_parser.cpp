#include "config_parser.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {

// 去除首尾空白。配置文件语法很轻量，不引入额外解析库。
std::string trim(const std::string& in) {
    std::size_t first = 0;
    while (first < in.size() && std::isspace(static_cast<unsigned char>(in[first]))) {
        ++first;
    }
    std::size_t last = in.size();
    while (last > first && std::isspace(static_cast<unsigned char>(in[last - 1]))) {
        --last;
    }
    return in.substr(first, last - first);
}

// 配置键大小写不敏感，统一转成大写后匹配。
std::string normalize_key(std::string key) {
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return key;
}

// 解析浮点数。失败时抛异常，load_config() 会带行号打印 warning。
double parse_double(const std::string& value) {
    char* end = nullptr;
    double out = std::strtod(value.c_str(), &end);
    if (end == value.c_str()) {
        throw std::runtime_error("invalid numeric value: " + value);
    }
    return out;
}

// 支持十进制和 0x 前缀十六进制整数。
uint32_t parse_u32(const std::string& value) {
    std::size_t idx = 0;
    unsigned long out = std::stoul(value, &idx, 0);
    if (idx == 0) {
        throw std::runtime_error("invalid integer value: " + value);
    }
    return static_cast<uint32_t>(out);
}

int parse_int(const std::string& value) {
    return static_cast<int>(parse_u32(value));
}

// 支持两种格式：
//   KEY VALUE
//   KEY = VALUE
// 并忽略 # 后面的注释。
bool split_key_value(const std::string& line, std::string& key, std::string& value) {
    std::string clean = line.substr(0, line.find('#'));
    clean = trim(clean);
    if (clean.empty()) return false;

    std::size_t eq = clean.find('=');
    if (eq != std::string::npos) {
        key = trim(clean.substr(0, eq));
        value = trim(clean.substr(eq + 1));
        return !key.empty() && !value.empty();
    }

    std::stringstream ss(clean);
    ss >> key >> value;
    return !key.empty() && !value.empty();
}

} // namespace

FlashConfig::FlashConfig()
    : chip_name("W25Q32JVSSIQ"),
      storage_file("storage_w25q.bin"),
      page_size(256),
      sector_size(4096),
      block32_size(32768),
      block64_size(65536),
      memory_size(4u * 1024u * 1024u),
      total_pages(0),
      sector_count(0),
      block32_count(0),
      block64_count(0),
      f_c_mhz(133.0),
      f_r_mhz(50.0),
      t_shsl_us(0.020),
      t_vsl_us(20.0),
      t_puw_us(5000.0),
      t_dp_us(3.0),
      t_res1_us(3.0),
      t_res2_us(1.8),
      t_sus_us(20.0),
      t_reset_us(30.0),
      t_w_us(10000.0),
      t_w_max_us(15000.0),
      t_bp1_us(0.0),
      t_bp1_max_us(0.0),
      t_bp2_us(0.0),
      t_bp2_max_us(0.0),
      t_pp_us(400.0),
      t_pp_max_us(3000.0),
      t_se_us(45000.0),
      t_se_max_us(400000.0),
      t_be32_us(120000.0),
      t_be32_max_us(1600000.0),
      t_be64_us(150000.0),
      t_be64_max_us(2000000.0),
      t_ce_us(10000000.0),
      t_ce_max_us(50000000.0),
      use_max_time(0),
      auto_complete(0),
      wrap_address(1),
      reset_storage_on_start(0) {
    // 默认值也要推导派生字段，这样没有配置文件时仍可运行。
    derive();
}

void FlashConfig::derive() {
    // W25Q 的几何层级必须整除：page -> sector -> block -> chip。
    if (page_size == 0 || sector_size == 0 || block32_size == 0 ||
        block64_size == 0 || memory_size == 0) {
        throw std::runtime_error("W25Q geometry values must be non-zero");
    }
    if (sector_size % page_size != 0 ||
        block32_size % sector_size != 0 ||
        block64_size % sector_size != 0 ||
        memory_size % block64_size != 0) {
        throw std::runtime_error("W25Q geometry values are not aligned");
    }
    total_pages = memory_size / page_size;
    sector_count = memory_size / sector_size;
    block32_count = memory_size / block32_size;
    block64_count = memory_size / block64_size;
}

std::size_t FlashConfig::total_size() const {
    return static_cast<std::size_t>(memory_size);
}

FlashConfig load_config(const std::string& filename) {
    FlashConfig cfg;
    std::ifstream in(filename.c_str());
    if (!in) {
        // 配置文件缺失时不直接失败，方便教学和快速试跑。
        std::cerr << "[WARN] Config file not found: " << filename
                  << ", using W25Q32JVSSIQ defaults\n";
        return cfg;
    }

    std::string line;
    int line_no = 0;
    while (std::getline(in, line)) {
        ++line_no;
        std::string key;
        std::string value;
        if (!split_key_value(line, key, value)) continue;
        key = normalize_key(key);

        try {
            // 只显式接受已知配置项，未知项保留 warning 以便发现拼写错误。
            if (key == "CHIP_NAME") cfg.chip_name = value;
            else if (key == "STORAGE_FILE") cfg.storage_file = value;
            else if (key == "PAGE_SIZE") cfg.page_size = parse_u32(value);
            else if (key == "SECTOR_SIZE") cfg.sector_size = parse_u32(value);
            else if (key == "BLOCK32_SIZE") cfg.block32_size = parse_u32(value);
            else if (key == "BLOCK64_SIZE") cfg.block64_size = parse_u32(value);
            else if (key == "MEMORY_SIZE") cfg.memory_size = parse_u32(value);
            else if (key == "F_C_MHZ") cfg.f_c_mhz = parse_double(value);
            else if (key == "F_R_MHZ") cfg.f_r_mhz = parse_double(value);
            else if (key == "T_SHSL_US") cfg.t_shsl_us = parse_double(value);
            else if (key == "T_VSL_US") cfg.t_vsl_us = parse_double(value);
            else if (key == "T_PUW_US") cfg.t_puw_us = parse_double(value);
            else if (key == "T_DP_US") cfg.t_dp_us = parse_double(value);
            else if (key == "T_RES1_US") cfg.t_res1_us = parse_double(value);
            else if (key == "T_RES2_US") cfg.t_res2_us = parse_double(value);
            else if (key == "T_SUS_US") cfg.t_sus_us = parse_double(value);
            else if (key == "T_RESET_US") cfg.t_reset_us = parse_double(value);
            else if (key == "T_W_US") cfg.t_w_us = parse_double(value);
            else if (key == "T_W_MAX_US") cfg.t_w_max_us = parse_double(value);
            else if (key == "T_BP1_US") cfg.t_bp1_us = parse_double(value);
            else if (key == "T_BP1_MAX_US") cfg.t_bp1_max_us = parse_double(value);
            else if (key == "T_BP2_US") cfg.t_bp2_us = parse_double(value);
            else if (key == "T_BP2_MAX_US") cfg.t_bp2_max_us = parse_double(value);
            else if (key == "T_PP_US") cfg.t_pp_us = parse_double(value);
            else if (key == "T_PP_MAX_US") cfg.t_pp_max_us = parse_double(value);
            else if (key == "T_SE_US") cfg.t_se_us = parse_double(value);
            else if (key == "T_SE_MAX_US") cfg.t_se_max_us = parse_double(value);
            else if (key == "T_BE32_US") cfg.t_be32_us = parse_double(value);
            else if (key == "T_BE32_MAX_US") cfg.t_be32_max_us = parse_double(value);
            else if (key == "T_BE64_US") cfg.t_be64_us = parse_double(value);
            else if (key == "T_BE64_MAX_US") cfg.t_be64_max_us = parse_double(value);
            else if (key == "T_CE_US") cfg.t_ce_us = parse_double(value);
            else if (key == "T_CE_MAX_US") cfg.t_ce_max_us = parse_double(value);
            else if (key == "USE_MAX_TIME") cfg.use_max_time = parse_int(value);
            else if (key == "AUTO_COMPLETE") cfg.auto_complete = parse_int(value);
            else if (key == "WRAP_ADDRESS") cfg.wrap_address = parse_int(value);
            else if (key == "RESET_STORAGE_ON_START") cfg.reset_storage_on_start = parse_int(value);
            else std::cerr << "[WARN] Unknown config key ignored: " << key << "\n";
        } catch (const std::exception& e) {
            std::cerr << "[WARN] " << filename << ":" << line_no << ": "
                      << e.what() << "\n";
        }
    }

    cfg.derive();
    return cfg;
}

void print_config(const FlashConfig& cfg, const std::string& filename) {
    // 日志中时间取近似整数，便于人工阅读。
    auto time_value = [](double value) {
        return static_cast<long long>(value + 0.5);
    };

    std::cout << "\n========== Flash 芯片配置信息 ==========\n";
    std::cout << "[信息] 成功加载配置文件：" << filename << "\n";
    std::cout << "========== Flash Config ==========\n";

    const int width = 24;
    std::cout << std::left;
    std::cout << std::setw(width) << "chip_name:" << cfg.chip_name << "\n";
    std::cout << std::setw(width) << "memory_size:" << cfg.memory_size << "\n";
    std::cout << std::setw(width) << "page_size:" << cfg.page_size << "\n";
    std::cout << std::setw(width) << "sector_size:" << cfg.sector_size << "\n";
    std::cout << std::setw(width) << "block32_size:" << cfg.block32_size << "\n";
    std::cout << std::setw(width) << "block64_size:" << cfg.block64_size << "\n";
    std::cout << std::setw(width) << "total_pages:" << cfg.total_pages << "\n";
    std::cout << std::setw(width) << "sector_count:" << cfg.sector_count << "\n";
    std::cout << std::setw(width) << "block32_count:" << cfg.block32_count << "\n";
    std::cout << std::setw(width) << "block64_count:" << cfg.block64_count << "\n";
    std::cout << std::setw(width) << "f_read_mhz:" << cfg.f_r_mhz << "\n";
    std::cout << std::setw(width) << "f_fast_mhz:" << cfg.f_c_mhz << "\n";
    std::cout << std::setw(width) << "t_puw:" << time_value(cfg.t_puw_us) << "\n";
    std::cout << std::setw(width) << "t_prog:" << time_value(cfg.use_max_time ? cfg.t_pp_max_us : cfg.t_pp_us) << "\n";
    std::cout << std::setw(width) << "t_erase_sector:" << time_value(cfg.use_max_time ? cfg.t_se_max_us : cfg.t_se_us) << "\n";
    std::cout << std::setw(width) << "t_erase_block32:" << time_value(cfg.use_max_time ? cfg.t_be32_max_us : cfg.t_be32_us) << "\n";
    std::cout << std::setw(width) << "t_erase_block64:" << time_value(cfg.use_max_time ? cfg.t_be64_max_us : cfg.t_be64_us) << "\n";
    std::cout << std::setw(width) << "t_chip_erase:" << time_value(cfg.use_max_time ? cfg.t_ce_max_us : cfg.t_ce_us) << "\n";
    std::cout << std::setw(width) << "storage_file:" << cfg.storage_file << "\n";
    std::cout << std::right;
    std::cout << "========================================\n";
}
