# Dust Sentinel Robot Bootloader 2027

基于 Zephyr RTOS 的 2027 哨兵机器人 EtherCAT Bootloader（MCU：`HPM5E31` / `hpm5e31gn1`）。

## Flash 分区布局（1 MiB XIP @ `0x80000000`）

| 分区 | 偏移 | 大小 | 用途 |
|---|---|---|---|
| `boot_partition` | `0x00000` | 256 KB | Bootloader |
| `slot0_partition` | `0x40000` | 320 KB | 正常区（APP 运行区） |
| `slot1_partition` | `0x90000` | 320 KB | 接收区 / 旧版备份区 |
| `boot_state_a_partition` | `0xE0000` | 4 KB | 持久化状态页 A（Ping-Pong + CRC32） |
| `boot_state_b_partition` | `0xE1000` | 4 KB | 持久化状态页 B（Ping-Pong + CRC32） |
| `scratch_partition` | `0xE2000` | 64 KB | 双区安全交换暂存区 |
| `storage_partition` | `0xF2000` | 56 KB | 预留存储区 |

## 核心特性

- **EtherCAT 在线升级**：256 B 双向 PDO 传输固件分片与控制指令，写入接收区后执行整包 CRC32 校验。
- **掉电保护与断点状态**：通过 A/B 双页 Ping-Pong + CRC32 记录烧录状态（`Idle` / `Receiving` / `RxVerified` / `FlashingApp` / `Trial` / `Reverting` / `RolledBack` / `Confirmed`），断电或异常重启可识别上次中断阶段。
- **看门狗试运行与自动回滚**：
  - `FlashApp` 通过 `scratch` 将新版换入正常区，旧版保留在接收区，随后进入 `Trial` 态。
  - `JumpApp` 启动 `HPM_EWDG0`（总线时钟，5000 ms 超时）后清理中断、HDMA 状态、D-Cache 并复位 EtherCAT PHY 跳转至 APP。
  - 若新固件未在超时前进入 `OP` 并确认（`Confirmed`），看门狗触发硬件复位，Bootloader 启动时自动从接收区恢复旧版并标记 `RolledBack`。

## 目录结构

```text
bootloader/
├── modules/
│   ├── boot_flash/     # 状态双页存储与 Flash 校验/交换/回滚
│   └── boot_jump/      # 看门狗启动、外设/缓存清理与跳转
├── project/            # Zephyr 工程配置与 Bootloader 主线程（trd_boot）
├── topic/
│   └── boot_state/     # Bootloader 与 APP 共用的状态/PDO 定义
├── LICENSE             # Apache-2.0
└── NOTICE
```

## 编译与烧录

```powershell
cd project
west build -b hpm5e31gn1
west flash
```

## 开源许可

本项目采用 [Apache-2.0](LICENSE) 协议，版权归属见 [NOTICE](NOTICE)。
