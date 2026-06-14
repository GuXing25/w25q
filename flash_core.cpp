#include "flash_core.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {

// Winbond W25Q32JVSSIQ 的固定 ID。JEDEC ID = EF 40 16。
const uint8_t MANUFACTURER_ID = 0xEF;
const uint8_t MEMORY_TYPE_ID = 0x40;
const uint8_t CAPACITY_ID = 0x16;
const uint8_t DEVICE_ID = 0x15;

// 命令分类函数用于 busy/suspend/reset 等全局状态门控。
bool is_program_type(EventType type) {
    return type == PAGE_PROGRAM || type == QUAD_PAGE_PROGRAM ||
           type == FAST_PAGE_PROGRAM || type == PROGRAM_SECURITY_REGISTER;
}

bool is_erase_type(EventType type) {
    return type == SECTOR_ERASE || type == BLOCK_ERASE_32K ||
           type == BLOCK_ERASE_64K || type == CHIP_ERASE ||
           type == ERASE_SECURITY_REGISTER;
}

bool is_status_read(EventType type) {
    return type == READ_STATUS_1 || type == READ_STATUS_2 || type == READ_STATUS_3;
}

long long time_us(double value) {
    return static_cast<long long>(value + 0.5);
}

// 日志中把地址同时解码成 block/sector/page/offset，方便对照数据手册。
struct AddressView {
    uint32_t block64;
    uint32_t block32;
    uint32_t sector;
    uint32_t page;
    uint32_t page_offset;
};

AddressView decode_addr(uint32_t addr, const FlashConfig& cfg) {
    AddressView v;
    v.block64 = addr / cfg.block64_size;
    v.block32 = addr / cfg.block32_size;
    v.sector = addr / cfg.sector_size;
    v.page = addr / cfg.page_size;
    v.page_offset = addr % cfg.page_size;
    return v;
}

void print_location(uint32_t addr, const FlashConfig& cfg) {
    AddressView v = decode_addr(addr, cfg);
    std::cout << "Block64=" << v.block64
              << ", Block32=" << v.block32
              << ", Sector=" << v.sector
              << ", Page=" << v.page
              << ", Offset=" << v.page_offset;
}

void print_data_hex(const char* title, const uint8_t* data, int len) {
    std::cout << title << " (" << len << " bytes):\n";
    if (data == nullptr || len <= 0) {
        std::cout << "[空缓冲区]\n";
        return;
    }
    int shown = std::min(len, 16);
    for (int i = 0; i < shown; ++i) {
        std::printf("%02X ", static_cast<unsigned>(data[i]));
    }
    std::printf("\n");
}

const char* erase_name(EventType type) {
    switch (type) {
        case SECTOR_ERASE: return "Sector擦除";
        case BLOCK_ERASE_32K: return "32KB Block擦除";
        case BLOCK_ERASE_64K: return "64KB Block擦除";
        case CHIP_ERASE: return "Chip擦除";
        default: return "擦除";
    }
}

} // namespace

PendingOperation::PendingOperation()
    : active(false),
      suspended(false),
      type(WAIT),
      addr(0),
      size(0),
      status_value(0),
      status_index(-1),
      security_index(-1),
      complete_time(0.0),
      remaining_time(0.0),
      data(),
      valid() {}

FlashCore::FlashCore(FlashChip& chip, const FlashConfig& cfg)
    : chip_(chip),
      cfg_(cfg),
      storage_(),
      now_us_(0.0),
      sr1_(0x00),
      sr2_(SR2_QE),
      sr3_(0x60),
      volatile_status_enable_(false),
      reset_enable_(false),
      deep_power_down_(false),
      wp_low_(false),
      wrap_bits_(0x10),
      pending_(),
      security_(),
      unique_id_{{0x25, 0x32, 0xA5, 0x5A, 0xEF, 0x40, 0x16, 0x26}},
      individual_locks_() {
    // Security Register 擦除态为 0xFF；每个寄存器 256B。
    for (std::size_t i = 0; i < security_.size(); ++i) {
        security_[i].assign(256, 0xFF);
    }
    // W25Q 在 WPS 独立保护模式下，上电/复位后所有锁默认锁定。
    reset_individual_locks();
    init_storage();
    std::cout << "[信息] 存储文件已挂载：" << cfg_.storage_file << "\n";
    std::cout << "[时间] 初始时间：0us\n";
    now_us_ += cfg_.t_vsl_us;
    chip_.current_time = now_us_;
}

FlashCore::~FlashCore() {
    if (storage_.is_open()) {
        storage_.flush();
        storage_.close();
    }
}

void FlashCore::init_storage() {
    // RESET_STORAGE_ON_START=1 用于可重复测试；否则复用已有阵列镜像。
    if (cfg_.reset_storage_on_start) {
        recreate_storage();
        return;
    }

    storage_.open(cfg_.storage_file.c_str(), std::ios::in | std::ios::out | std::ios::binary);
    bool recreate = !storage_.is_open();
    if (!recreate) {
        storage_.seekg(0, std::ios::end);
        std::streamoff size = storage_.tellg();
        recreate = size != static_cast<std::streamoff>(cfg_.memory_size);
        storage_.close();
    }

    if (recreate) {
        recreate_storage();
    } else {
        storage_.open(cfg_.storage_file.c_str(), std::ios::in | std::ios::out | std::ios::binary);
        load_page_status();
    }
}

void FlashCore::recreate_storage() {
    // NOR Flash 擦除态为全 1，所以新建主阵列镜像时写满 0xFF。
    storage_.open(cfg_.storage_file.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
    if (!storage_) {
        throw std::runtime_error("failed to create W25Q storage file");
    }

    std::vector<uint8_t> erase_chunk(4096, 0xFF);
    uint32_t remaining = cfg_.memory_size;
    while (remaining > 0) {
        uint32_t n = std::min<uint32_t>(remaining, static_cast<uint32_t>(erase_chunk.size()));
        storage_.write(reinterpret_cast<const char*>(erase_chunk.data()), n);
        remaining -= n;
    }
    storage_.close();

    storage_.open(cfg_.storage_file.c_str(), std::ios::in | std::ios::out | std::ios::binary);
    if (!storage_) {
        throw std::runtime_error("failed to reopen W25Q storage file");
    }
    for (std::size_t i = 0; i < chip_.pages.size(); ++i) {
        chip_.pages[i].status = FREE;
        chip_.pages[i].program_count = 0;
    }
}

void FlashCore::load_page_status() {
    // 复用已有镜像时，扫描每个 page 是否仍为全 0xFF，恢复页级元数据。
    std::vector<uint8_t> page(cfg_.page_size, 0xFF);
    for (uint32_t i = 0; i < cfg_.total_pages; ++i) {
        storage_.seekg(static_cast<std::streamoff>(i) * cfg_.page_size);
        storage_.read(reinterpret_cast<char*>(page.data()), page.size());
        bool erased = std::all_of(page.begin(), page.end(), [](uint8_t v) { return v == 0xFF; });
        chip_.pages[i].status = erased ? FREE : VALID;
    }
    storage_.clear();
}

uint32_t FlashCore::normalize_addr(uint32_t addr) const {
    // W25Q32 是 24-bit 地址设备；模型用 wrap_address 控制是否允许越界回绕。
    if (cfg_.wrap_address) return addr % cfg_.memory_size;
    return addr;
}

uint32_t FlashCore::align_down(uint32_t addr, uint32_t size) const {
    return addr - (addr % size);
}

bool FlashCore::range_valid(uint32_t addr, uint32_t len) const {
    if (len == 0) return addr < cfg_.memory_size;
    if (addr >= cfg_.memory_size) return false;
    return len <= cfg_.memory_size - addr;
}

bool FlashCore::range_overlaps(uint32_t a, uint32_t len, const Range& r) const {
    uint32_t b = a + len;
    return a < r.second && b > r.first;
}

std::vector<FlashCore::Range> FlashCore::protected_ranges() const {
    // 传统状态寄存器保护：SEC/TB/BP[2:0] 先计算基础保护区；
    // CMP=1 时再对保护区取反。
    const uint32_t m = cfg_.memory_size;
    const uint8_t bp = static_cast<uint8_t>((sr1_ & SR1_BP_MASK) >> 2);
    const bool sec = (sr1_ & SR1_SEC) != 0;
    const bool tb = (sr1_ & SR1_TB) != 0;
    const bool cmp = (sr2_ & SR2_CMP) != 0;
    std::vector<Range> base;

    const uint32_t k4 = 4u * 1024u;
    const uint32_t k8 = 8u * 1024u;
    const uint32_t k16 = 16u * 1024u;
    const uint32_t k32 = 32u * 1024u;

    auto upper = [&](uint32_t n) { base.push_back(Range(m - n, m)); };
    auto lower = [&](uint32_t n) { base.push_back(Range(0, n)); };
    auto all = [&]() { base.push_back(Range(0, m)); };

    if (bp == 0) {
        // No array protection.
    } else if (bp == 7) {
        all();
    } else if (!sec) {
        // SEC=0：按 64KiB block 粒度保护上方或下方区域。
        uint32_t size = 0;
        switch (bp) {
            case 1: size = 64u * 1024u; break;
            case 2: size = 128u * 1024u; break;
            case 3: size = 256u * 1024u; break;
            case 4: size = 512u * 1024u; break;
            case 5: size = 1024u * 1024u; break;
            case 6: size = 2u * 1024u * 1024u; break;
            default: break;
        }
        if (size != 0) {
            if (tb) lower(size);
            else upper(size);
        }
    } else {
        // SEC=1：按较小粒度保护顶部/底部区域，适合 boot sector 风格保护。
        uint32_t size = 0;
        switch (bp) {
            case 1: size = k4; break;
            case 2: size = k8; break;
            case 3: size = k16; break;
            case 4:
            case 5:
            case 6: size = k32; break;
            default: break;
        }
        if (size != 0) {
            if (tb) lower(size);
            else upper(size);
        }
    }

    if (!cmp) return base;

    // CMP=1 表示保护范围取补集。base 为空时，补集就是全片保护。
    if (base.empty()) return std::vector<Range>(1, Range(0, m));

    std::sort(base.begin(), base.end());
    std::vector<Range> out;
    uint32_t cursor = 0;
    for (std::size_t i = 0; i < base.size(); ++i) {
        if (cursor < base[i].first) out.push_back(Range(cursor, base[i].first));
        cursor = std::max(cursor, base[i].second);
    }
    if (cursor < m) out.push_back(Range(cursor, m));
    return out;
}

bool FlashCore::is_range_protected(uint32_t addr, uint32_t len) const {
    // WPS=1 时优先使用独立 Block/Sector Lock，不再使用 BP 保护范围。
    if ((sr3_ & SR3_WPS) != 0) {
        return is_individual_range_locked(addr, len);
    }

    std::vector<Range> ranges = protected_ranges();
    for (std::size_t i = 0; i < ranges.size(); ++i) {
        if (range_overlaps(addr, len, ranges[i])) return true;
    }
    return false;
}

int FlashCore::individual_lock_index(uint32_t addr) const {
    // 独立锁映射规则：
    // - 第一个 64KiB block 拆成 16 个 4KiB sector 锁；
    // - 最后一个 64KiB block 也拆成 16 个 4KiB sector 锁；
    // - 中间区域按 64KiB block 锁。
    addr = normalize_addr(addr);
    const uint32_t block = addr / cfg_.block64_size;
    const uint32_t sector_in_block = (addr % cfg_.block64_size) / cfg_.sector_size;

    if (block == 0) return static_cast<int>(sector_in_block);
    if (block == cfg_.block64_count - 1) return 16 + static_cast<int>(sector_in_block);
    return 32 + static_cast<int>(block - 1);
}

bool FlashCore::is_individual_range_locked(uint32_t addr, uint32_t len) const {
    // 检查一个范围是否跨过任意锁定的保护单元。
    if (len == 0) len = 1;
    uint32_t cursor = addr;
    uint32_t end = addr + len;
    while (cursor < end) {
        int idx = individual_lock_index(cursor);
        if (idx < 0 || static_cast<std::size_t>(idx) >= individual_locks_.size()) return true;
        if (individual_locks_[idx]) return true;

        uint32_t next = align_down(cursor, cfg_.sector_size) + cfg_.sector_size;
        if (cursor >= cfg_.block64_size && cursor < cfg_.memory_size - cfg_.block64_size) {
            next = align_down(cursor, cfg_.block64_size) + cfg_.block64_size;
        }
        cursor = std::max(cursor + 1, std::min(next, end));
    }
    return false;
}

void FlashCore::reset_individual_locks() {
    // W25Q 独立锁在上电和 reset 后默认全锁。
    individual_locks_.assign(32 + (cfg_.block64_count > 2 ? cfg_.block64_count - 2 : 0), 1);
}

bool FlashCore::status_register_locked() const {
    // SRL 直接锁状态寄存器；SRP + /WP low 且 QE=0 时也锁状态寄存器。
    const bool srp = (sr1_ & SR1_SRP) != 0;
    const bool srl = (sr2_ & SR2_SRL) != 0;
    if (srl) return true;
    if (srp && wp_low_ && !qe_enabled()) return true;
    return false;
}

bool FlashCore::write_allowed_after_power_up(const char* op) const {
    // tPUW：上电后的一段写禁止窗口。窗口内写类命令被忽略。
    if (now_us_ >= cfg_.t_puw_us) return true;
    std::cout << "[信息] W25Q忽略写类指令：" << op
              << " | 上电写禁止窗口未结束，当前时间：" << time_us(now_us_)
              << "us, tPUW=" << time_us(cfg_.t_puw_us) << "us\n";
    return false;
}

bool FlashCore::is_wip() const { return (sr1_ & SR1_WIP) != 0; }
bool FlashCore::is_wel() const { return (sr1_ & SR1_WEL) != 0; }
bool FlashCore::qe_enabled() const { return (sr2_ & SR2_QE) != 0; }

void FlashCore::set_wip(bool value) {
    // WIP 同步更新外层 FlashChip 状态，方便测试从硬件外壳观察 busy。
    if (value) sr1_ |= SR1_WIP;
    else sr1_ &= static_cast<uint8_t>(~SR1_WIP);
    chip_.busy = value;
    chip_.state = deep_power_down_ ? STATE_DEEP_POWER_DOWN : (value ? STATE_BUSY : STATE_IDLE);
}

void FlashCore::set_wel(bool value) {
    if (value) sr1_ |= SR1_WEL;
    else sr1_ &= static_cast<uint8_t>(~SR1_WEL);
}

void FlashCore::set_sus(EventType type, bool value) {
    (void)type;
    if (value) sr2_ |= SR2_SUS;
    else sr2_ &= static_cast<uint8_t>(~SR2_SUS);
}

void FlashCore::advance_time(double us) {
    // 所有时间推进都集中在这里，这样 pending 操作到期检查不会遗漏。
    if (us > 0) now_us_ += us;
    chip_.current_time = now_us_;
    complete_pending_if_ready();
}

double FlashCore::clocks_to_us(double clocks, double freq_mhz) const {
    if (freq_mhz <= 0.0) return 0.0;
    return clocks / freq_mhz;
}

double FlashCore::read_bus_time(EventType type, uint32_t len) const {
    // 读时间 = opcode/address/dummy/data 的时钟数 / 频率 + tSHSL。
    // 这里用命令类型粗略区分 Standard / Fast / Dual / Quad 的总线宽度。
    double clocks = 8.0 + 24.0 + len * 8.0;
    double freq = cfg_.f_c_mhz;
    switch (type) {
        case READ_DATA:
            freq = cfg_.f_r_mhz;
            break;
        case FAST_READ:
        case READ_SECURITY_REGISTER:
        case READ_SFDP:
            clocks += 8.0;
            break;
        case DUAL_OUTPUT_FAST_READ:
            clocks = 8.0 + 24.0 + 8.0 + len * 4.0;
            break;
        case DUAL_IO_FAST_READ:
            clocks = 8.0 + (24.0 + 8.0) / 2.0 + len * 4.0;
            break;
        case QUAD_OUTPUT_FAST_READ:
            clocks = 8.0 + 24.0 + 8.0 + len * 2.0;
            break;
        case QUAD_IO_FAST_READ:
            clocks = 8.0 + (24.0 + 8.0) / 4.0 + 4.0 + len * 2.0;
            break;
        case QUAD_IO_WORD_FAST_READ:
            clocks = 8.0 + (24.0 + 8.0) / 4.0 + 2.0 + len * 2.0;
            break;
        default:
            break;
    }
    return clocks_to_us(clocks, freq) + cfg_.t_shsl_us;
}

double FlashCore::program_bus_time(EventType type, uint32_t len) const {
    // Program 的总线阶段只包括 opcode/address/data 传输；
    // 真正的内部编程时间由 internal_time() 返回并进入 pending。
    double clocks = 8.0 + 24.0 + len * 8.0;
    if (type == QUAD_PAGE_PROGRAM) clocks = 8.0 + 24.0 + len * 2.0;
    return clocks_to_us(clocks, cfg_.f_c_mhz) + cfg_.t_shsl_us;
}

double FlashCore::internal_time(EventType type, uint32_t len) const {
    (void)len;
    // W25Q 的 program/erase/write-status 都是内部自定时操作。
    switch (type) {
        case WRITE_STATUS_1:
        case WRITE_STATUS_2:
        case WRITE_STATUS_3:
            return cfg_.use_max_time ? cfg_.t_w_max_us : cfg_.t_w_us;
        case PAGE_PROGRAM:
        case QUAD_PAGE_PROGRAM:
        case FAST_PAGE_PROGRAM:
        case PROGRAM_SECURITY_REGISTER:
            return cfg_.use_max_time ? cfg_.t_pp_max_us : cfg_.t_pp_us;
        case SECTOR_ERASE:
        case ERASE_SECURITY_REGISTER:
            return cfg_.use_max_time ? cfg_.t_se_max_us : cfg_.t_se_us;
        case BLOCK_ERASE_32K:
            return cfg_.use_max_time ? cfg_.t_be32_max_us : cfg_.t_be32_us;
        case BLOCK_ERASE_64K:
            return cfg_.use_max_time ? cfg_.t_be64_max_us : cfg_.t_be64_us;
        case CHIP_ERASE:
            return cfg_.use_max_time ? cfg_.t_ce_max_us : cfg_.t_ce_us;
        default:
            return 0.0;
    }
}

void FlashCore::fill_repeating(uint8_t* buf, int len, uint8_t value) {
    if (buf == nullptr || len <= 0) return;
    std::fill(buf, buf + len, value);
}

void FlashCore::fill_read_buffer(uint8_t* buf, int len, uint32_t addr, EventType type) {
    if (buf == nullptr || len <= 0) return;
    addr = normalize_addr(addr);

    const bool wrap_enabled =
        (type == QUAD_IO_FAST_READ || type == QUAD_IO_WORD_FAST_READ) &&
        ((wrap_bits_ & 0x10) == 0);

    if (!wrap_enabled) {
        // 普通读按字节顺序读取主阵列；若允许回绕则越界地址回到 0。
        for (int i = 0; i < len; ++i) {
            uint32_t a = addr + static_cast<uint32_t>(i);
            if (cfg_.wrap_address) a %= cfg_.memory_size;
            if (a >= cfg_.memory_size) {
                buf[i] = 0xFF;
                continue;
            }
            storage_.seekg(a);
            storage_.read(reinterpret_cast<char*>(&buf[i]), 1);
        }
        storage_.clear();
        return;
    }

    uint32_t wrap_len = 8;
    // Set Burst with Wrap 只影响 Quad I/O 系列读。wrap 范围在同一页内。
    switch ((wrap_bits_ >> 5) & 0x03) {
        case 0: wrap_len = 8; break;
        case 1: wrap_len = 16; break;
        case 2: wrap_len = 32; break;
        case 3: wrap_len = 64; break;
    }
    const uint32_t page_base = addr - (addr % cfg_.page_size);
    const uint32_t offset = addr % cfg_.page_size;
    const uint32_t section = (offset / wrap_len) * wrap_len;
    for (int i = 0; i < len; ++i) {
        uint32_t inner = section + ((offset - section + static_cast<uint32_t>(i)) % wrap_len);
        uint32_t a = normalize_addr(page_base + inner);
        storage_.seekg(a);
        storage_.read(reinterpret_cast<char*>(&buf[i]), 1);
    }
    storage_.clear();
}

void FlashCore::read_status(FlashEvent& event, uint8_t value) {
    fill_repeating(event.getBuf(), event.getLen(), value);
    advance_time(read_bus_time(event.getType(), std::max(1, event.getLen())));
    std::cout << "[状态] " << FlashEvent::name(event.getType())
              << " = 0x" << std::hex << static_cast<int>(value) << std::dec << "\n";
    std::cout << "[时间] 状态读取完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::read_id(FlashEvent& event, bool dual_or_quad) {
    (void)dual_or_quad;
    uint8_t* buf = event.getBuf();
    if (buf == nullptr || event.getLen() <= 0) return;
    bool device_first = (event.getAddr() & 1u) != 0;
    for (int i = 0; i < event.getLen(); ++i) {
        bool even = (i % 2) == 0;
        buf[i] = (even == device_first) ? DEVICE_ID : MANUFACTURER_ID;
    }
    advance_time(read_bus_time(event.getType(), event.getLen()));
    print_data_hex("[数据] W25Q制造商/设备ID", event.getBuf(), event.getLen());
    std::cout << "[硬件(W25Q)] 制造商/设备ID读取完成\n";
    std::cout << "[时间] 读取操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::read_jedec(FlashEvent& event) {
    uint8_t ids[3] = {MANUFACTURER_ID, MEMORY_TYPE_ID, CAPACITY_ID};
    uint8_t* buf = event.getBuf();
    if (buf != nullptr) {
        for (int i = 0; i < event.getLen(); ++i) buf[i] = ids[i % 3];
    }
    advance_time(read_bus_time(event.getType(), std::max(1, event.getLen())));
    print_data_hex("[数据] W25Q JEDEC ID", event.getBuf(), event.getLen());
    std::cout << "[硬件(W25Q)] JEDEC ID读取完成\n";
    std::cout << "[时间] 读取操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::read_unique_id(FlashEvent& event) {
    uint8_t* buf = event.getBuf();
    if (buf != nullptr) {
        for (int i = 0; i < event.getLen(); ++i) buf[i] = unique_id_[i % unique_id_.size()];
    }
    advance_time(read_bus_time(event.getType(), std::max(1, event.getLen())) + clocks_to_us(32, cfg_.f_c_mhz));
    print_data_hex("[数据] W25Q Unique ID", event.getBuf(), event.getLen());
    std::cout << "[硬件(W25Q)] Unique ID读取完成\n";
    std::cout << "[时间] 读取操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::read_sfdp(FlashEvent& event) {
    std::vector<uint8_t> sfdp(256, 0xFF);
    sfdp[0] = 'S';
    sfdp[1] = 'F';
    sfdp[2] = 'D';
    sfdp[3] = 'P';
    sfdp[4] = 0x06;
    sfdp[5] = 0x01;
    sfdp[8] = 0x00;
    sfdp[9] = 0x01;
    sfdp[10] = 0x00;
    sfdp[11] = 0xFF;

    uint8_t* buf = event.getBuf();
    if (buf != nullptr) {
        uint32_t offset = event.getAddr() & 0xFFu;
        for (int i = 0; i < event.getLen(); ++i) buf[i] = sfdp[(offset + i) & 0xFFu];
    }
    advance_time(read_bus_time(event.getType(), std::max(1, event.getLen())));
    print_data_hex("[数据] W25Q SFDP读取内容", event.getBuf(), event.getLen());
    std::cout << "[硬件(W25Q)] SFDP读取完成\n";
    std::cout << "[时间] 读取操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::read_security(FlashEvent& event) {
    uint8_t* buf = event.getBuf();
    if (buf == nullptr || event.getLen() <= 0) return;
    int idx = decode_security_index(event.getAddr());
    if (idx < 0) {
        fill_repeating(buf, event.getLen(), 0xFF);
    } else {
        uint32_t offset = event.getAddr() & 0xFFu;
        for (int i = 0; i < event.getLen(); ++i) {
            buf[i] = security_[idx][(offset + i) & 0xFFu];
        }
    }
    advance_time(read_bus_time(event.getType(), event.getLen()));
    print_data_hex("[数据] W25Q安全寄存器读取内容", event.getBuf(), event.getLen());
    std::cout << "[硬件(W25Q)] 读取Security Register：Index=" << (idx + 1) << "\n";
    std::cout << "[时间] 读取操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

bool FlashCore::require_wel(const char* op) {
    if (is_wel()) return true;
    std::cout << "[错误] W25Q执行失败：" << op << " 需要先执行Write Enable，当前WEL=0\n";
    return false;
}

bool FlashCore::require_qe(const char* op) {
    if (qe_enabled()) return true;
    std::cout << "[错误] W25Q执行失败：" << op << " 需要QE=1\n";
    return false;
}

void FlashCore::start_pending(EventType type,
                              uint32_t addr,
                              uint32_t size,
                              const std::vector<uint8_t>& data,
                              const std::vector<uint8_t>& valid,
                              double internal_us,
                              int status_index,
                              uint8_t status_value,
                              int security_index) {
    // 启动内部自定时阶段。此时主机命令已经通过 SPI 总线送入，
    // 接下来设备进入 WIP=1，直到 complete_time 才真正落盘/改寄存器。
    pending_.active = true;
    pending_.suspended = false;
    pending_.type = type;
    pending_.addr = addr;
    pending_.size = size;
    pending_.data = data;
    pending_.valid = valid;
    pending_.status_index = status_index;
    pending_.status_value = status_value;
    pending_.security_index = security_index;
    pending_.remaining_time = internal_us;
    pending_.complete_time = now_us_ + internal_us;
    set_wip(true);

    if (cfg_.auto_complete) {
        advance_time(internal_us);
    }
}

void FlashCore::complete_pending_if_ready() {
    // 挂起状态下即使时间超过 complete_time 也不能完成，必须先 resume。
    if (!pending_.active || pending_.suspended) return;
    if (now_us_ + 1e-9 < pending_.complete_time) return;
    complete_pending_operation();
}

void FlashCore::complete_pending_operation() {
    if (!pending_.active) return;
    // 只有 apply_* 会真正修改 storage 文件、状态寄存器或 Security Register。
    switch (pending_.type) {
        case PAGE_PROGRAM:
        case QUAD_PAGE_PROGRAM:
        case FAST_PAGE_PROGRAM:
            apply_program();
            break;
        case SECTOR_ERASE:
        case BLOCK_ERASE_32K:
        case BLOCK_ERASE_64K:
        case CHIP_ERASE:
            apply_erase(pending_.addr, pending_.size);
            break;
        case WRITE_STATUS_1:
        case WRITE_STATUS_2:
        case WRITE_STATUS_3:
            apply_write_status();
            break;
        case PROGRAM_SECURITY_REGISTER:
            apply_security_program();
            break;
        case ERASE_SECURITY_REGISTER:
            apply_security_erase();
            break;
        default:
            break;
    }
    pending_ = PendingOperation();
    // W25Q 的自定时写/擦/写状态完成后，WEL 自动清零，WIP 清零。
    set_wel(false);
    set_wip(false);
}

void FlashCore::apply_program() {
    std::vector<uint8_t> page(cfg_.page_size, 0xFF);
    storage_.seekg(pending_.addr);
    storage_.read(reinterpret_cast<char*>(page.data()), page.size());
    storage_.clear();

    for (uint32_t i = 0; i < cfg_.page_size && i < pending_.valid.size(); ++i) {
        // NOR program 只能把 1 写成 0，用 old & new 建模。
        if (pending_.valid[i]) page[i] = static_cast<uint8_t>(page[i] & pending_.data[i]);
    }

    storage_.seekp(pending_.addr);
    storage_.write(reinterpret_cast<const char*>(page.data()), page.size());
    storage_.flush();
    storage_.clear();

    Page& meta = chip_.page_for_addr(pending_.addr);
    meta.status = std::all_of(page.begin(), page.end(), [](uint8_t v) { return v == 0xFF; }) ? FREE : VALID;
    ++meta.program_count;

    print_data_hex("[数据] W25Q写入内容", pending_.data.data(), static_cast<int>(pending_.size));
    std::cout << "[硬件(W25Q)] 写入Page数据到" << cfg_.storage_file << "：";
    print_location(pending_.addr, cfg_);
    std::cout << "\n";
    std::cout << "[时间] 写入操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::apply_erase(uint32_t addr, uint32_t size) {
    // 擦除把目标范围恢复到 0xFF，并把范围内页元数据重置为 FREE。
    std::vector<uint8_t> chunk(4096, 0xFF);
    uint32_t remaining = size;
    uint32_t cursor = addr;
    while (remaining > 0) {
        uint32_t n = std::min<uint32_t>(remaining, static_cast<uint32_t>(chunk.size()));
        storage_.seekp(cursor);
        storage_.write(reinterpret_cast<const char*>(chunk.data()), n);
        cursor += n;
        remaining -= n;
    }
    storage_.flush();
    storage_.clear();

    uint32_t first_page = addr / cfg_.page_size;
    uint32_t page_count = size / cfg_.page_size;
    for (uint32_t i = 0; i < page_count; ++i) {
        chip_.pages[first_page + i].status = FREE;
        chip_.pages[first_page + i].program_count = 0;
    }

    std::cout << "[硬件(W25Q)] " << erase_name(pending_.type) << "完成：";
    print_location(addr, cfg_);
    std::cout << ", Size=" << size << " bytes\n";
    std::cout << "[时间] 擦除操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::apply_write_status() {
    // SR1 的 WIP/WEL 由状态机维护，写状态寄存器不能直接覆盖低两位。
    if (pending_.status_index == 1) {
        sr1_ = static_cast<uint8_t>((sr1_ & 0x03u) | (pending_.status_value & 0xFCu));
    } else if (pending_.status_index == 2) {
        // LB1/LB2/LB3 是 OTP 锁定位，只允许从 0 变成 1。
        const uint8_t lb_mask = SR2_LB1 | SR2_LB2 | SR2_LB3;
        uint8_t lb = static_cast<uint8_t>((sr2_ | pending_.status_value) & lb_mask);
        uint8_t sus = static_cast<uint8_t>(sr2_ & SR2_SUS);
        uint8_t writable = static_cast<uint8_t>(pending_.status_value & (SR2_SRL | SR2_QE | SR2_CMP));
        sr2_ = static_cast<uint8_t>(sus | lb | writable);
    } else if (pending_.status_index == 3) {
        // SR3 当前只建模 WPS 和驱动强度 DRV 位。
        sr3_ = static_cast<uint8_t>(pending_.status_value & (SR3_WPS | SR3_DRV_MASK));
    }
    volatile_status_enable_ = false;
    std::cout << "[硬件(W25Q)] 写状态寄存器完成：SR1=0x"
              << std::hex << static_cast<int>(sr1_)
              << ", SR2=0x" << static_cast<int>(sr2_)
              << ", SR3=0x" << static_cast<int>(sr3_)
              << std::dec << "\n";
    std::cout << "[时间] 写状态寄存器完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::apply_security_program() {
    if (pending_.security_index < 0 || pending_.security_index >= 3) return;
    std::vector<uint8_t>& reg = security_[pending_.security_index];
    for (std::size_t i = 0; i < pending_.valid.size(); ++i) {
        // Security Register 也按 NOR 语义编程：只能 1->0。
        if (pending_.valid[i]) reg[i] = static_cast<uint8_t>(reg[i] & pending_.data[i]);
    }
    print_data_hex("[数据] W25Q安全寄存器写入内容", pending_.data.data(), static_cast<int>(pending_.size));
    std::cout << "[硬件(W25Q)] Program Security Register完成：Index="
              << (pending_.security_index + 1) << "\n";
    std::cout << "[时间] 写入操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::apply_security_erase() {
    if (pending_.security_index < 0 || pending_.security_index >= 3) return;
    std::fill(security_[pending_.security_index].begin(), security_[pending_.security_index].end(), 0xFF);
    std::cout << "[硬件(W25Q)] Erase Security Register完成：Index="
              << (pending_.security_index + 1) << "\n";
    std::cout << "[时间] 擦除操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

int FlashCore::decode_security_index(uint32_t addr) const {
    // W25Q Security Register 使用 0x001000/0x002000/0x003000 风格地址选择。
    uint32_t high = (addr >> 8) & 0xFFu;
    if (high == 0x10) return 0;
    if (high == 0x20) return 1;
    if (high == 0x30) return 2;
    return -1;
}

bool FlashCore::security_locked(int index) const {
    // SR2 的 LB1/LB2/LB3 分别锁定三个 Security Register。
    if (index == 0) return (sr2_ & SR2_LB1) != 0;
    if (index == 1) return (sr2_ & SR2_LB2) != 0;
    if (index == 2) return (sr2_ & SR2_LB3) != 0;
    return true;
}

void FlashCore::reset_device(bool from_command) {
    (void)from_command;
    // 软件复位清易失状态：WIP/WEL/SUS、易失写状态使能、wrap、deep power-down、
    // 独立锁。主阵列和 Security Register 内容不被擦除。
    pending_ = PendingOperation();
    set_wip(false);
    set_wel(false);
    sr2_ &= static_cast<uint8_t>(~SR2_SUS);
    volatile_status_enable_ = false;
    reset_enable_ = false;
    wrap_bits_ = 0x10;
    deep_power_down_ = false;
    reset_individual_locks();
    chip_.state = STATE_IDLE;
    advance_time(cfg_.t_reset_us);
}

void FlashCore::execute_write_enable() {
    // WREN 也受 tPUW 限制；上电写禁止窗口内不会置 WEL。
    if (!write_allowed_after_power_up("WRITE_ENABLE")) return;
    set_wel(true);
    advance_time(clocks_to_us(8, cfg_.f_c_mhz) + cfg_.t_shsl_us);
    std::cout << "[控制(W25Q)] Write Enable完成：WEL=1\n";
}

void FlashCore::execute_write_disable() {
    set_wel(false);
    volatile_status_enable_ = false;
    advance_time(clocks_to_us(8, cfg_.f_c_mhz) + cfg_.t_shsl_us);
    std::cout << "[控制(W25Q)] Write Disable完成：WEL=0\n";
}

void FlashCore::execute_write_status(FlashEvent& event, int index) {
    // 写状态寄存器既可以通过普通 WREN，也可以通过 Volatile SR Write Enable。
    if (!write_allowed_after_power_up(FlashEvent::name(event.getType()))) return;
    const uint8_t* buf = event.getBuf();
    if (buf == nullptr || event.getLen() < 1) {
        std::cout << "[错误] W25Q写状态寄存器失败：无数据字节\n";
        return;
    }
    if (!is_wel() && !volatile_status_enable_) {
        std::cout << "[错误] W25Q写状态寄存器失败：WEL=0且未启用易失性写状态\n";
        return;
    }
    if (status_register_locked()) {
        std::cout << "[错误] W25Q写状态寄存器失败：状态寄存器受保护\n";
        return;
    }

    advance_time(program_bus_time(event.getType(), 1));
    if (volatile_status_enable_ && !is_wel()) {
        // 易失写状态路径立即生效，不进入 WIP 自定时周期。
        pending_.status_index = index;
        pending_.status_value = buf[0];
        apply_write_status();
        return;
    }
    start_pending(event.getType(), 0, 0, std::vector<uint8_t>(), std::vector<uint8_t>(),
                  internal_time(event.getType(), 1), index, buf[0], -1);
}

void FlashCore::execute_set_burst_with_wrap(FlashEvent& event) {
    // 只保存 wrap 相关位，实际读数据时由 fill_read_buffer() 使用。
    const uint8_t* buf = event.getBuf();
    if (buf != nullptr && event.getLen() > 0) wrap_bits_ = static_cast<uint8_t>(buf[0] & 0x70u);
    advance_time(clocks_to_us(8 + 24 + 8, cfg_.f_c_mhz) + cfg_.t_shsl_us);
}

void FlashCore::execute_read(FlashEvent& event) {
    // Quad 读需要 QE=1；W25Q32JVSSIQ 默认 QE=1，但状态寄存器仍可修改。
    if ((event.getType() == QUAD_OUTPUT_FAST_READ ||
         event.getType() == QUAD_IO_FAST_READ ||
         event.getType() == QUAD_IO_WORD_FAST_READ) && !require_qe(FlashEvent::name(event.getType()))) {
        return;
    }
    if (event.getType() == QUAD_IO_WORD_FAST_READ && (event.getAddr() & 1u)) {
        std::cout << "[错误] W25Q读取失败：QUAD_IO_WORD_FAST_READ要求A0=0\n";
        return;
    }
    if (!cfg_.wrap_address && !range_valid(event.getAddr(), static_cast<uint32_t>(event.getLen()))) {
        std::cout << "[错误] W25Q读取失败：地址越界\n";
        return;
    }
    fill_read_buffer(event.getBuf(), event.getLen(), event.getAddr(), event.getType());
    advance_time(read_bus_time(event.getType(), std::max(1, event.getLen())));
    print_data_hex("[数据] W25Q读取内容", event.getBuf(), event.getLen());
    std::cout << "[硬件(W25Q)] 读取Page数据：";
    print_location(normalize_addr(event.getAddr()), cfg_);
    std::cout << "\n";
    std::cout << "[时间] 读取操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::execute_program(FlashEvent& event) {
    // Program 命令必须满足 tPUW 结束、WEL=1、目标未保护。
    if (!write_allowed_after_power_up(FlashEvent::name(event.getType()))) return;
    if (!require_wel(FlashEvent::name(event.getType()))) return;
    if (event.getType() == QUAD_PAGE_PROGRAM && !require_qe("QUAD_PAGE_PROGRAM")) return;
    const uint8_t* buf = event.getBuf();
    if (buf == nullptr || event.getLen() <= 0) {
        std::cout << "[错误] W25Q写失败：无数据字节\n";
        return;
    }

    uint32_t addr = normalize_addr(event.getAddr());
    uint32_t page_base = addr - (addr % cfg_.page_size);
    if (is_range_protected(page_base, cfg_.page_size)) {
        std::cout << "[错误] W25Q写失败：Page受保护 | ";
        print_location(page_base, cfg_);
        std::cout << "\n";
        return;
    }

    std::vector<uint8_t> data(cfg_.page_size, 0xFF);
    std::vector<uint8_t> valid(cfg_.page_size, 0);
    uint32_t offset = addr % cfg_.page_size;
    for (int i = 0; i < event.getLen(); ++i) {
        // Page Program 超过页尾时在同一页内回绕覆盖页缓冲。
        uint32_t at = (offset + static_cast<uint32_t>(i)) % cfg_.page_size;
        data[at] = buf[i];
        valid[at] = 1;
    }

    advance_time(program_bus_time(event.getType(), static_cast<uint32_t>(event.getLen())));
    start_pending(event.getType(), page_base, cfg_.page_size, data, valid,
                  internal_time(event.getType(), static_cast<uint32_t>(event.getLen())));
}

void FlashCore::execute_erase(FlashEvent& event) {
    // Erase 地址只用于选择所在 sector/block，低位会向下对齐。
    if (!write_allowed_after_power_up(FlashEvent::name(event.getType()))) return;
    if (!require_wel(FlashEvent::name(event.getType()))) return;

    uint32_t addr = normalize_addr(event.getAddr());
    uint32_t size = cfg_.sector_size;
    if (event.getType() == BLOCK_ERASE_32K) size = cfg_.block32_size;
    else if (event.getType() == BLOCK_ERASE_64K) size = cfg_.block64_size;
    else if (event.getType() == CHIP_ERASE) {
        addr = 0;
        size = cfg_.memory_size;
    }
    addr = align_down(addr, size);

    if (!range_valid(addr, size)) {
        std::cout << "[错误] W25Q擦除失败：地址越界\n";
        return;
    }
    if (is_range_protected(addr, size)) {
        std::cout << "[错误] W25Q擦除失败：目标区域受保护 | ";
        print_location(addr, cfg_);
        std::cout << "\n";
        return;
    }

    advance_time(clocks_to_us(event.getType() == CHIP_ERASE ? 8 : 32, cfg_.f_c_mhz) + cfg_.t_shsl_us);
    start_pending(event.getType(), addr, size, std::vector<uint8_t>(), std::vector<uint8_t>(),
                  internal_time(event.getType(), size));
}

void FlashCore::execute_suspend() {
    // Chip Erase 不允许挂起；普通 program/sector/block erase 可挂起。
    if (!pending_.active || pending_.suspended || pending_.type == CHIP_ERASE ||
        (!is_program_type(pending_.type) && !is_erase_type(pending_.type))) {
        std::cout << "[信息] W25Q挂起指令被忽略：当前没有可挂起的Program/Erase操作\n";
        return;
    }
    advance_time(cfg_.t_sus_us);
    // 记录剩余内部时间，resume 后继续执行剩余部分。
    pending_.remaining_time = std::max(0.0, pending_.complete_time - now_us_);
    pending_.suspended = true;
    set_sus(pending_.type, true);
    set_wip(false);
    std::cout << "[控制(W25Q)] Program/Erase Suspend完成\n";
    std::cout << "[时间] 挂起操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::execute_resume() {
    if (!pending_.active || !pending_.suspended || is_wip()) {
        std::cout << "[信息] W25Q恢复指令被忽略：SUS=0或WIP=1\n";
        return;
    }
    set_sus(pending_.type, false);
    pending_.suspended = false;
    // 重新计算绝对完成时间，而不是沿用挂起前的 complete_time。
    pending_.complete_time = now_us_ + pending_.remaining_time;
    set_wip(true);
    advance_time(clocks_to_us(8, cfg_.f_c_mhz) + cfg_.t_shsl_us);
    std::cout << "[控制(W25Q)] Program/Erase Resume完成\n";
}

void FlashCore::execute_deep_power_down() {
    // 忙期间进入 Deep Power-Down 被忽略。
    if (is_wip()) {
        std::cout << "[信息] W25Q Deep Power-Down被忽略：内部操作进行中\n";
        return;
    }
    advance_time(clocks_to_us(8, cfg_.f_c_mhz) + cfg_.t_dp_us);
    deep_power_down_ = true;
    chip_.state = STATE_DEEP_POWER_DOWN;
    std::cout << "[控制(W25Q)] 进入Deep Power-Down模式\n";
    std::cout << "[时间] 掉电操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::execute_release_power_down(FlashEvent& event) {
    // Release Power-Down 可选返回 Device ID；如果用户提供 buffer，则填充 ID。
    if (event.getBuf() != nullptr && event.getLen() > 0) {
        fill_repeating(event.getBuf(), event.getLen(), DEVICE_ID);
    }
    advance_time((event.getBuf() != nullptr && event.getLen() > 0) ? cfg_.t_res2_us : cfg_.t_res1_us);
    deep_power_down_ = false;
    chip_.state = STATE_IDLE;
    std::cout << "[控制(W25Q)] 退出Deep Power-Down模式\n";
    std::cout << "[时间] 唤醒操作完成，当前时间：" << time_us(now_us_) << "us\n";
}

void FlashCore::execute_block_lock(FlashEvent& event, bool locked) {
    // 单个保护单元的锁/解锁。是否真正参与保护由 SR3.WPS 决定。
    if (!write_allowed_after_power_up(FlashEvent::name(event.getType()))) return;
    if (!require_wel(FlashEvent::name(event.getType()))) return;
    int idx = individual_lock_index(event.getAddr());
    if (idx < 0 || static_cast<std::size_t>(idx) >= individual_locks_.size()) {
        std::cout << "[错误] W25Q独立锁操作失败：地址越界\n";
        return;
    }
    individual_locks_[idx] = locked ? 1 : 0;
    set_wel(false);
    advance_time(clocks_to_us(32, cfg_.f_c_mhz) + cfg_.t_shsl_us);
    std::cout << "[控制(W25Q)] Individual Block/Sector "
              << (locked ? "Lock" : "Unlock") << "完成：";
    print_location(normalize_addr(event.getAddr()), cfg_);
    std::cout << ", Lock=" << static_cast<int>(individual_locks_[idx]) << "\n";
}

void FlashCore::execute_global_block_lock(bool locked) {
    // 批量设置所有独立锁。
    if (!write_allowed_after_power_up(locked ? "GLOBAL_BLOCK_LOCK" : "GLOBAL_BLOCK_UNLOCK")) return;
    if (!require_wel(locked ? "GLOBAL_BLOCK_LOCK" : "GLOBAL_BLOCK_UNLOCK")) return;
    std::fill(individual_locks_.begin(), individual_locks_.end(), locked ? 1 : 0);
    set_wel(false);
    advance_time(clocks_to_us(8, cfg_.f_c_mhz) + cfg_.t_shsl_us);
    std::cout << "[控制(W25Q)] Global Block/Sector "
              << (locked ? "Lock" : "Unlock") << "完成\n";
}

void FlashCore::execute_read_block_lock(FlashEvent& event) {
    uint8_t* buf = event.getBuf();
    if (buf == nullptr || event.getLen() <= 0) return;
    int idx = individual_lock_index(event.getAddr());
    uint8_t value = 0x01;
    if (idx >= 0 && static_cast<std::size_t>(idx) < individual_locks_.size()) {
        value = individual_locks_[idx] ? 0x01 : 0x00;
    }
    fill_repeating(buf, event.getLen(), value);
    advance_time(read_bus_time(event.getType(), std::max(1, event.getLen())));
    std::cout << "[状态] READ_BLOCK_LOCK = 0x"
              << std::hex << static_cast<int>(value) << std::dec << " | ";
    print_location(normalize_addr(event.getAddr()), cfg_);
    std::cout << "\n";
}

void FlashCore::execute_enable_reset() {
    // Reset 必须先执行 Enable Reset；其它命令会取消 reset_enable_。
    reset_enable_ = true;
    advance_time(clocks_to_us(8, cfg_.f_c_mhz) + cfg_.t_shsl_us);
    std::cout << "[控制(W25Q)] Enable Reset完成\n";
}

void FlashCore::execute_reset() {
    if (!reset_enable_) {
        std::cout << "[信息] W25Q Reset被忽略：缺少Enable Reset\n";
        return;
    }
    reset_device(true);
    std::cout << "[控制(W25Q)] 软件复位完成\n";
}

void FlashCore::execute_wait(FlashEvent& event) {
    advance_time(event.getWaitUs());
}

void FlashCore::execute(FlashEvent& event) {
    // 统一命令入口：
    // 1. 先结算到期 pending；
    // 2. 检查 reset/deep-power-down/busy 全局门控；
    // 3. 再按 EventType 分派到具体命令函数。
    complete_pending_if_ready();

    const EventType type = event.getType();

    if (reset_enable_ && type != RESET_DEVICE && type != ENABLE_RESET) {
        reset_enable_ = false;
    }

    // Deep Power-Down 中只接受 Release 和 Device ID 读取。
    if (deep_power_down_ && type != RELEASE_POWER_DOWN && type != READ_DEVICE_ID) {
        std::cout << "[信息] W25Q处于Deep Power-Down，忽略指令："
                  << FlashEvent::name(type) << "\n";
        return;
    }

    if (is_wip() && !is_status_read(type) && type != WAIT && type != PROGRAM_ERASE_SUSPEND) {
        // WIP=1 时，除状态读、WAIT 和 Suspend 外，其它命令拒绝。
        std::cout << "[信息] W25Q正忙(WIP=1)，拒绝指令："
                  << FlashEvent::name(type) << "\n";
        return;
    }

    switch (type) {
        case WRITE_ENABLE: execute_write_enable(); break;
        case WRITE_DISABLE: execute_write_disable(); break;
        case READ_STATUS_1: read_status(event, sr1_); break;
        case READ_STATUS_2: read_status(event, sr2_); break;
        case READ_STATUS_3: read_status(event, sr3_); break;
        case WRITE_STATUS_1: execute_write_status(event, 1); break;
        case WRITE_STATUS_2: execute_write_status(event, 2); break;
        case WRITE_STATUS_3: execute_write_status(event, 3); break;
        case WRITE_ENABLE_VOLATILE_STATUS:
            if (!write_allowed_after_power_up("WRITE_ENABLE_VOLATILE_STATUS")) break;
            volatile_status_enable_ = true;
            advance_time(clocks_to_us(8, cfg_.f_c_mhz) + cfg_.t_shsl_us);
            break;
        case READ_DATA:
        case FAST_READ:
        case DUAL_OUTPUT_FAST_READ:
        case DUAL_IO_FAST_READ:
        case QUAD_OUTPUT_FAST_READ:
        case QUAD_IO_FAST_READ:
        case QUAD_IO_WORD_FAST_READ:
            execute_read(event);
            break;
        case SET_BURST_WITH_WRAP: execute_set_burst_with_wrap(event); break;
        case PAGE_PROGRAM:
        case QUAD_PAGE_PROGRAM:
        case FAST_PAGE_PROGRAM:
            execute_program(event);
            break;
        case SECTOR_ERASE:
        case BLOCK_ERASE_32K:
        case BLOCK_ERASE_64K:
        case CHIP_ERASE:
            execute_erase(event);
            break;
        case PROGRAM_ERASE_SUSPEND: execute_suspend(); break;
        case PROGRAM_ERASE_RESUME: execute_resume(); break;
        case DEEP_POWER_DOWN_CMD: execute_deep_power_down(); break;
        case RELEASE_POWER_DOWN:
        case READ_DEVICE_ID:
            execute_release_power_down(event);
            break;
        case READ_MANUFACTURER_DEVICE_ID: read_id(event, false); break;
        case READ_MANUFACTURER_DEVICE_ID_DUAL: read_id(event, true); break;
        case READ_MANUFACTURER_DEVICE_ID_QUAD:
            if (require_qe("READ_MANUFACTURER_DEVICE_ID_QUAD")) read_id(event, true);
            break;
        case READ_JEDEC_ID: read_jedec(event); break;
        case READ_UNIQUE_ID: read_unique_id(event); break;
        case READ_SECURITY_REGISTER: read_security(event); break;
        case ERASE_SECURITY_REGISTER: {
            if (!write_allowed_after_power_up("ERASE_SECURITY_REGISTER")) break;
            if (!require_wel("ERASE_SECURITY_REGISTER")) break;
            int idx = decode_security_index(event.getAddr());
            if (idx < 0 || security_locked(idx)) {
                std::cerr << "[W25Q] ERASE_SECURITY_REGISTER ignored: invalid or locked register\n";
                break;
            }
            advance_time(clocks_to_us(32, cfg_.f_c_mhz) + cfg_.t_shsl_us);
            start_pending(type, 0, 256, std::vector<uint8_t>(), std::vector<uint8_t>(),
                          internal_time(type, 256), -1, 0, idx);
            break;
        }
        case PROGRAM_SECURITY_REGISTER: {
            if (!write_allowed_after_power_up("PROGRAM_SECURITY_REGISTER")) break;
            if (!require_wel("PROGRAM_SECURITY_REGISTER")) break;
            const uint8_t* buf = event.getBuf();
            int idx = decode_security_index(event.getAddr());
            if (buf == nullptr || event.getLen() <= 0 || idx < 0 || security_locked(idx)) {
                std::cerr << "[W25Q] PROGRAM_SECURITY_REGISTER ignored: invalid, empty, or locked\n";
                break;
            }
            std::vector<uint8_t> data(256, 0xFF);
            std::vector<uint8_t> valid(256, 0);
            uint32_t offset = event.getAddr() & 0xFFu;
            for (int i = 0; i < event.getLen(); ++i) {
                uint32_t at = (offset + static_cast<uint32_t>(i)) & 0xFFu;
                data[at] = buf[i];
                valid[at] = 1;
            }
            advance_time(program_bus_time(type, static_cast<uint32_t>(event.getLen())));
            start_pending(type, 0, 256, data, valid, internal_time(type, event.getLen()), -1, 0, idx);
            break;
        }
        case READ_SFDP: read_sfdp(event); break;
        case READ_BLOCK_LOCK: execute_read_block_lock(event); break;
        case INDIVIDUAL_BLOCK_LOCK: execute_block_lock(event, true); break;
        case INDIVIDUAL_BLOCK_UNLOCK: execute_block_lock(event, false); break;
        case GLOBAL_BLOCK_LOCK: execute_global_block_lock(true); break;
        case GLOBAL_BLOCK_UNLOCK: execute_global_block_lock(false); break;
        case ENABLE_RESET: execute_enable_reset(); break;
        case RESET_DEVICE: execute_reset(); break;
        case WAIT: execute_wait(event); break;
        default: break;
    }
}
