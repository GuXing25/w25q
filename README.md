# W25Q32JVSSIQ SPI NOR Flash 软件模型

这是一个基于 Winbond **W25Q32JVSSIQ** 数据手册整理的 C++ 命令级行为模型。

项目关注软件可观察行为：存储阵列、SPI/Dual/Quad SPI 指令、读写擦、状态寄存器、busy 时序、保护机制、Deep Power-Down、Reset、SFDP 和 Security Register。它不模拟电压、电流、封装，也不模拟逐 SCLK 的真实 SPI 波形。

## 分层结构

代码沿用当前目录下几个 Flash 项目的分层框架：

```text
config_parser -> flash_hardware -> flash_event -> flash_core -> ftl -> flash_test -> main
```

各模块职责：

- `config_parser.*`：读取 `w25q.conf`，生成 `FlashConfig`。
- `flash_hardware.*`：保存页级元数据、busy 状态和当前时间。
- `flash_event.*`：封装一次上层提交的 Flash 命令事件。
- `flash_core.*`：实现 W25Q32JVSSIQ 的核心命令行为。
- `ftl.*`：简单控制器/FTL 外观层，负责 FIFO 命令队列。
- `flash_test.*`：内置端到端行为测试。
- `main.cpp`：程序入口。

## 存储结构

W25Q32JVSSIQ 是 32Mbit SPI NOR Flash：

```text
4 MiB array: 0x000000 - 0x3FFFFF
├── 64 x 64 KiB blocks
├── 128 x 32 KiB blocks
├── 1024 x 4 KiB sectors
└── 16384 x 256 B programmable pages
```

后端阵列镜像文件是：

```text
storage_w25q.bin
```

默认配置会在每次运行时重建该文件，大小为 4 MiB，初始内容全为 `0xFF`。

## 已实现行为

- 24-bit 字节地址。
- `BUSY/WIP`、`WEL`、`SUS` 状态机。
- 三个状态寄存器：`SR1`、`SR2`、`SR3`。
- `QE` 控制 Quad 指令；当前模型默认 `QE=1`。
- `SEC/TB/BP[2:0] + CMP` 阵列保护范围。
- `SR3.WPS=1` 时启用独立 Block/Sector Lock。
- 上电和 Reset 后独立锁默认全锁。
- `SRP/SRL + /WP` 状态寄存器保护。
- `LB1/LB2/LB3` Security Register OTP 锁位。
- NOR 页编程语义：`new_value = old_value & input_value`，只能把 bit 从 `1` 写成 `0`。
- Page Program 超过 256 B 页尾时在同一页内回绕。
- 4 KiB sector erase。
- 32 KiB block erase。
- 64 KiB block erase。
- chip erase。
- Program/Erase Suspend 和 Resume。
- Deep Power-Down 和 Release。
- `66h + 99h` 软件复位序列。
- 3 个 256 B Security Register。
- 简化 SFDP、Unique ID、Device ID 和 JEDEC ID 读取。
- 上电写禁止窗口 `tPUW=5ms`：窗口内写使能、写、擦、写状态寄存器会被忽略。
- 事件驱动 busy 模式：program/erase/write-status 进入 pending，`WAIT` 或状态轮询推进时间。

## 主要指令事件

```text
WRITE_ENABLE / WRITE_DISABLE
READ_STATUS_1 / READ_STATUS_2 / READ_STATUS_3
WRITE_STATUS_1 / WRITE_STATUS_2 / WRITE_STATUS_3
WRITE_ENABLE_VOLATILE_STATUS

READ_DATA / FAST_READ
DUAL_OUTPUT_FAST_READ / DUAL_IO_FAST_READ
QUAD_OUTPUT_FAST_READ / QUAD_IO_FAST_READ / QUAD_IO_WORD_FAST_READ
SET_BURST_WITH_WRAP

PAGE_PROGRAM / QUAD_PAGE_PROGRAM / FAST_PAGE_PROGRAM
SECTOR_ERASE / BLOCK_ERASE_32K / BLOCK_ERASE_64K / CHIP_ERASE
PROGRAM_ERASE_SUSPEND / PROGRAM_ERASE_RESUME

DEEP_POWER_DOWN_CMD / RELEASE_POWER_DOWN
READ_DEVICE_ID / READ_MANUFACTURER_DEVICE_ID
READ_MANUFACTURER_DEVICE_ID_DUAL / READ_MANUFACTURER_DEVICE_ID_QUAD
READ_JEDEC_ID / READ_UNIQUE_ID

READ_SECURITY_REGISTER / ERASE_SECURITY_REGISTER / PROGRAM_SECURITY_REGISTER
READ_SFDP

READ_BLOCK_LOCK
INDIVIDUAL_BLOCK_LOCK / INDIVIDUAL_BLOCK_UNLOCK
GLOBAL_BLOCK_LOCK / GLOBAL_BLOCK_UNLOCK

ENABLE_RESET / RESET_DEVICE
WAIT
```

## 构建和运行

```bash
cd /home/wsl/project/w25q
make clean && make
./w25q_sim
```

也可以直接：

```bash
make run
```

清理可执行文件和存储镜像：

```bash
make clean
```

## 配置文件

默认配置文件是：

```text
w25q.conf
```

配置格式支持：

```text
KEY VALUE
KEY = VALUE
```

`#` 后面的内容会被当作注释忽略。

常用配置项：

```text
MEMORY_SIZE 4194304
PAGE_SIZE 256
SECTOR_SIZE 4096
BLOCK32_SIZE 32768
BLOCK64_SIZE 65536
F_R_MHZ 50
F_C_MHZ 133
T_PUW_US 5000
T_PP_US 400
T_SE_US 45000
T_BE32_US 120000
T_BE64_US 150000
T_CE_US 10000000
RESET_STORAGE_ON_START 1
```

说明：

- `USE_MAX_TIME=0`：使用典型时序。
- `USE_MAX_TIME=1`：使用最大时序。
- `AUTO_COMPLETE=0`：program/erase/write-status 进入 pending，等待时间推进后完成。
- `AUTO_COMPLETE=1`：启动内部操作后立即推进到完成时间。
- `WRAP_ADDRESS=1`：地址超过 `0x3FFFFF` 后回绕到 `0x000000`。
- `RESET_STORAGE_ON_START=1`：每次运行重建 `storage_w25q.bin`。

## 核心执行流程

```text
main.cpp
  -> load_config("w25q.conf")
  -> FlashChip
  -> FlashCore
  -> FTL
  -> flash_test_run()
  -> FTL::run()
  -> FlashCore::execute()
```

`FlashCore::execute()` 会先处理全局状态：

- pending 操作是否到期。
- 是否处于 Deep Power-Down。
- 是否 `WIP=1`。
- 是否处于 reset enable 窗口。
- 写类命令是否已经过了 `tPUW`。

然后再根据 `EventType` 分派到具体命令实现。

## 内置测试覆盖

`flash_test.cpp` 当前验证：

- JEDEC ID：`EF 40 16`。
- 默认 `QE=1`。
- `tPUW` 后执行 `WREN -> 4 KiB sector erase -> BUSY 轮询`。
- Page Program 和 Read。
- 不擦除二次编程：`0xAA & 0xF0 = 0xA0`。
- Quad Page Program 和 Quad Read。
- `WPS=1` 后独立锁默认保护，解锁后才能擦写。
- Security Register 擦除、编程和读取。
- Deep Power-Down 中普通命令被忽略，Release 后恢复。

正常结束会输出：

```text
Test Result: PASS
```

## 适合继续扩展的位置

- 新增命令：`flash_event.h`、`FlashEvent::name()`、`FlashCore::execute()`。
- 修改状态寄存器语义：`flash_core.cpp` 中的 `apply_write_status()`。
- 修改保护范围：`protected_ranges()`、`is_range_protected()`、`is_individual_range_locked()`。
- 修改读写擦时序：`read_bus_time()`、`program_bus_time()`、`internal_time()`。
- 修改测试：`flash_test.cpp`。

## 模型边界

这个项目是命令级软件模型：

- 不模拟真实 SPI 引脚波形。
- 不模拟电气特性。
- 不模拟封装差异。
- 不模拟磨损均衡和坏块管理。
- `FTL` 只是简单事件队列，不是完整存储控制器。

未验证！！！
