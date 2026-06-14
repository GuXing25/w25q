#include "flash_event.h"

#include <algorithm>

FlashEvent::FlashEvent(EventType type,
                       uint32_t addr,
                       double start,
                       const FlashConfig* cfg,
                       uint8_t* buf,
                       int len,
                       double wait_us)
    : type_(type),
      addr_(addr),
      start_(start),
      duration_(estimate_duration(type, cfg, len, wait_us)),
      end_(start + duration_),
      wait_us_(wait_us),
      external_buf_(buf),
      len_(len),
      owned_data_() {
    // 写类事件排队后可能稍后才执行，因此要复制输入 payload；
    // 读类事件不能复制，因为执行结果要写回调用者提供的 buf。
    if (buf != nullptr && len > 0 && owns_payload(type)) {
        owned_data_.assign(buf, buf + len);
    }
}

uint8_t* FlashEvent::getBuf() {
    // 若事件拥有 payload，则返回内部副本；否则返回外部缓冲区。
    if (!owned_data_.empty()) return owned_data_.data();
    return external_buf_;
}

const uint8_t* FlashEvent::getBuf() const {
    if (!owned_data_.empty()) return owned_data_.data();
    return external_buf_;
}

bool FlashEvent::owns_payload(EventType type) {
    // 只有会消费主机写入数据的命令需要拥有 payload。
    switch (type) {
        case WRITE_STATUS_1:
        case WRITE_STATUS_2:
        case WRITE_STATUS_3:
        case SET_BURST_WITH_WRAP:
        case PAGE_PROGRAM:
        case QUAD_PAGE_PROGRAM:
        case FAST_PAGE_PROGRAM:
        case PROGRAM_SECURITY_REGISTER:
            return true;
        default:
            return false;
    }
}

double FlashEvent::estimate_duration(EventType type, const FlashConfig* cfg, int len, double wait_us) {
    // 这里的 duration 主要保留旧项目字段语义；FlashCore 会按总线阶段
    // 和内部自定时阶段重新推进真实仿真时间。
    if (type == WAIT) return wait_us;
    if (cfg == nullptr) return 0.0;
    switch (type) {
        case PAGE_PROGRAM:
        case QUAD_PAGE_PROGRAM:
        case FAST_PAGE_PROGRAM:
        case PROGRAM_SECURITY_REGISTER:
            return cfg->use_max_time ? cfg->t_pp_max_us : cfg->t_pp_us;
        case SECTOR_ERASE:
        case ERASE_SECURITY_REGISTER:
            return cfg->use_max_time ? cfg->t_se_max_us : cfg->t_se_us;
        case BLOCK_ERASE_32K:
            return cfg->use_max_time ? cfg->t_be32_max_us : cfg->t_be32_us;
        case BLOCK_ERASE_64K:
            return cfg->use_max_time ? cfg->t_be64_max_us : cfg->t_be64_us;
        case CHIP_ERASE:
            return cfg->use_max_time ? cfg->t_ce_max_us : cfg->t_ce_us;
        case WRITE_STATUS_1:
        case WRITE_STATUS_2:
        case WRITE_STATUS_3:
            return cfg->use_max_time ? cfg->t_w_max_us : cfg->t_w_us;
        case DEEP_POWER_DOWN_CMD:
            return cfg->t_dp_us;
        case RELEASE_POWER_DOWN:
        case READ_DEVICE_ID:
            return cfg->t_res1_us;
        case RESET_DEVICE:
            return cfg->t_reset_us;
        default:
            return std::max(0, len) * 8.0 / cfg->f_c_mhz;
    }
}

const char* FlashEvent::name(EventType type) {
    switch (type) {
        case WRITE_ENABLE: return "WRITE_ENABLE";
        case WRITE_DISABLE: return "WRITE_DISABLE";
        case READ_STATUS_1: return "READ_STATUS_1";
        case READ_STATUS_2: return "READ_STATUS_2";
        case READ_STATUS_3: return "READ_STATUS_3";
        case WRITE_STATUS_1: return "WRITE_STATUS_1";
        case WRITE_STATUS_2: return "WRITE_STATUS_2";
        case WRITE_STATUS_3: return "WRITE_STATUS_3";
        case WRITE_ENABLE_VOLATILE_STATUS: return "WRITE_ENABLE_VOLATILE_STATUS";
        case READ_DATA: return "READ_DATA";
        case FAST_READ: return "FAST_READ";
        case DUAL_OUTPUT_FAST_READ: return "DUAL_OUTPUT_FAST_READ";
        case DUAL_IO_FAST_READ: return "DUAL_IO_FAST_READ";
        case QUAD_OUTPUT_FAST_READ: return "QUAD_OUTPUT_FAST_READ";
        case QUAD_IO_FAST_READ: return "QUAD_IO_FAST_READ";
        case QUAD_IO_WORD_FAST_READ: return "QUAD_IO_WORD_FAST_READ";
        case SET_BURST_WITH_WRAP: return "SET_BURST_WITH_WRAP";
        case PAGE_PROGRAM: return "PAGE_PROGRAM";
        case QUAD_PAGE_PROGRAM: return "QUAD_PAGE_PROGRAM";
        case FAST_PAGE_PROGRAM: return "FAST_PAGE_PROGRAM";
        case SECTOR_ERASE: return "SECTOR_ERASE";
        case BLOCK_ERASE_32K: return "BLOCK_ERASE_32K";
        case BLOCK_ERASE_64K: return "BLOCK_ERASE_64K";
        case CHIP_ERASE: return "CHIP_ERASE";
        case PROGRAM_ERASE_SUSPEND: return "PROGRAM_ERASE_SUSPEND";
        case PROGRAM_ERASE_RESUME: return "PROGRAM_ERASE_RESUME";
        case DEEP_POWER_DOWN_CMD: return "DEEP_POWER_DOWN";
        case RELEASE_POWER_DOWN: return "RELEASE_POWER_DOWN";
        case READ_DEVICE_ID: return "READ_DEVICE_ID";
        case READ_MANUFACTURER_DEVICE_ID: return "READ_MANUFACTURER_DEVICE_ID";
        case READ_MANUFACTURER_DEVICE_ID_DUAL: return "READ_MANUFACTURER_DEVICE_ID_DUAL";
        case READ_MANUFACTURER_DEVICE_ID_QUAD: return "READ_MANUFACTURER_DEVICE_ID_QUAD";
        case READ_JEDEC_ID: return "READ_JEDEC_ID";
        case READ_UNIQUE_ID: return "READ_UNIQUE_ID";
        case READ_SECURITY_REGISTER: return "READ_SECURITY_REGISTER";
        case ERASE_SECURITY_REGISTER: return "ERASE_SECURITY_REGISTER";
        case PROGRAM_SECURITY_REGISTER: return "PROGRAM_SECURITY_REGISTER";
        case READ_SFDP: return "READ_SFDP";
        case READ_BLOCK_LOCK: return "READ_BLOCK_LOCK";
        case INDIVIDUAL_BLOCK_LOCK: return "INDIVIDUAL_BLOCK_LOCK";
        case INDIVIDUAL_BLOCK_UNLOCK: return "INDIVIDUAL_BLOCK_UNLOCK";
        case GLOBAL_BLOCK_LOCK: return "GLOBAL_BLOCK_LOCK";
        case GLOBAL_BLOCK_UNLOCK: return "GLOBAL_BLOCK_UNLOCK";
        case ENABLE_RESET: return "ENABLE_RESET";
        case RESET_DEVICE: return "RESET_DEVICE";
        case WAIT: return "WAIT";
        default: return "UNKNOWN";
    }
}
