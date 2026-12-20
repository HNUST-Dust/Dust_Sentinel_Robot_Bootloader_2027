# Bootloader 运行逻辑、权限问题与兜底机制说明

> 本文基于当前仓库实际代码梳理：
> - Bootloader 主线程：[trd_boot.cpp](file:///e:/Zephyr/projects/bootloader/project/thread/boot/trd_boot.cpp)
> - 状态与 PDO 定义：[boot_state.hpp](file:///e:/Zephyr/projects/bootloader/topic/boot_state/boot_state.hpp)
> - 跳转与硬件看门狗：[boot_jump.cpp](file:///e:/Zephyr/projects/bootloader/modules/boot_jump/boot_jump.cpp)
> - App 侧 EtherCAT 联动：[trd_ecat.cpp](file:///e:/Zephyr/projects/sentinel/project/thread/ecat/trd_ecat.cpp)

---

## 一、从上电到跳转的完整逻辑

### 1. 状态机总览

```mermaid
stateDiagram-v2
    [*] --> Idle: 首次上电/无升级
    [*] --> RolledBack: Trial/Reverting 异常复位后自动回退
    Idle --> Receiving: StartUpdate
    Receiving --> Receiving: WriteChunk (顺序偏移)
    Receiving --> RxVerified: VerifyRx (CRC32 通过)
    Receiving --> Idle: Abort
    RxVerified --> FlashingApp: FlashApp
    FlashingApp --> Trial: SwapRxAndApp 成功
    FlashingApp --> RolledBack: 交换失败且回退成功
    FlashingApp --> Idle: 交换与回退均失败 (ResetToIdle)
    Trial --> Confirmed: App 正常进入 OP 并 ConfirmApp()
    Trial --> RolledBack: 未确认前看门狗/异常复位
    Confirmed --> Idle: 下次 JumpApp 非试运行清理
    RolledBack --> Idle: 下次 JumpApp 清理或重新 StartUpdate
```

### 2. 上电初始化与恢复（`thread_init`）
1. 初始化 Flash 管理器（`flash_mgr_.Init()`），从双备份状态分区读取持久化的 `PersistentRecord`（`state_store_.Load(record_)`），并检测 `slot0` 是否非空。
2. 若上次掉电或复位前处于异常中间态，Bootloader 会自动执行兜底：
   - **`Trial` / `Reverting`**：说明新版 App 试运行期间未完成确认即复位（例如看门狗超时），调用 `PerformRollback()` 从接收区（`slot1`）将旧版固件换回 `slot0`，置为 `RolledBack`；若回退失败则调用 `ResetToIdle()` 回到 `Idle`。
   - **`Receiving`**：置 `interrupted_ |= 0x01`，向 TxPDO 报告上次接收被打断。
   - **`FlashingApp`**：置 `interrupted_ |= 0x02`、`app_valid = 0`，优先尝试 `PerformRollback()` 恢复旧版；若无有效旧版或回退失败，则 `ResetToIdle()` 清空状态，确保上位机仍可重新 `StartUpdate`。
3. 初始化 EtherCAT 从站（`EcatEscHpm` + `PhyRtl8201f`）与初始 TxPDO 快照，等待上位机扫描枚举。

### 3. 1 ms 主循环与 EtherCAT 通讯（`Task`）
Bootloader 通过 `1 ms` 定时器唤醒主线程 `Task`，每拍执行：
1. **刷新 TxPDO（256 字节）**：通过 `RefreshInputsSnapshot()` 上报 `magic = 0x544F4F42`（`"BOOT"`）、`node_mode = Bootloader(1)`、当前 `boot_state`、`last_error`、`app_valid`、`ack_cmd_seq`、`rx_bytes`、`target_size`、`target_crc32`、`interrupted`。
2. **轮询 EtherCAT**：`slave_.SetInputs(inputs_)` + `slave_.Poll()` 交换过程数据。
3. **命令执行条件**：仅当网口链路连通（`link_up`）且 EtherCAT 状态机进入 **`AlState::Op`（`0x08`）** 时，才调用 `ProcessCommand()` 处理上位机 RxPDO。

### 4. 上位机命令解析与去重（`ProcessCommand`）
RxPDO 需满足 `magic == 0x444D4342`（`"BCMD"`）、`cmd_seq != 0` 且 `cmd_seq != last_cmd_seq_`（按序号去重，防止 1 ms 轮询重复触发）：

- **`StartUpdate`**：调用 `BeginRx(target_size)` 准备接收区，保存 `target_size` / `target_crc32`，持久化状态为 `Receiving`。
- **`WriteChunk`**：仅在 `Receiving` 态有效；校验分片长度（`1..224` 字节）与连续偏移 `offset == rx_bytes`，写入接收区并累加 `rx_bytes`。
- **`VerifyRx`**：仅在 `Receiving` 且 `rx_bytes == target_size` 时有效；回读接收区做整包 CRC32 校验，通过后进入 `RxVerified`。
- **`FlashApp`**：在 `RxVerified`（或断点续传 `FlashingApp`）态有效；先校验并保存当前 `slot0` 旧版信息（`old_size` / `old_crc32`），进入 `FlashingApp` 后通过 `scratch` 分区将新版换入 `slot0`（旧版保留在接收区）。成功后记录新 `app_size` / `app_crc32`、`app_valid = 1`，进入 `Trial`。
- **`JumpApp`**：
  - 若处于 `FlashingApp` / `Reverting`、`app_valid == 0` 或 `slot0` 为空，拒绝跳转（`NoValidApp`）。
  - 若 `app_size > 0` 且 `slot0` CRC32 不匹配：仅在 `Trial` 态严格拒绝（`CrcMismatch`）；在 `Confirmed` / `Idle` / `RolledBack` 态视为开发者手动烧录，清空过期 `app_size` / `app_crc32` 后正常放行。
  - 置位 `jump_pending_ = true`；`Trial` 态设置 `jump_with_wdt_ = true`（开启 5000 ms 硬件看门狗），非 `Trial` 态则清理状态回到 `Idle`。
- **`Abort`**：在 `app_valid != 0` 且非 `FlashingApp` / `Reverting` 时，放弃未完成接收回到 `Idle`。

### 5. 延迟跳转与 PHY 断链重枚举
`jump_pending_` 置位后：
1. 停止 `1 ms` 定时器并延时 `20 ms`，确保最后一个 TxPDO 响应发出。
2. 触发 `phy_reset_gpios` 复位 RTL8201F PHY `5 ms`，**主动断开以太网链路**，使上位机立即感知掉线并在 App 启动后重新枚举从站。
3. 调用 `JumpToApp(0x80040000, jump_with_wdt_, 5000)`：停用 UART0 中断与 HDMA、可选启动 `HPM_EWDG0` 硬件看门狗、清空 PMP 与 RISC-V 中断寄存器、刷 D-Cache/指令屏障后跳转到 App。

### 6. App 侧联动（`sentinel/project/thread/ecat/trd_ecat.cpp`）
- **试运行确认**：App 正常运行并进入 EtherCAT `AlState::Op` 后，喂狗并调用 `boot_confirm_.ConfirmApp()`，将状态从 `Trial` 更新为 `Confirmed`。
- **上位机踢回 Bootloader**：只要 `operational` 为真且收到 `outputs.header.magic == kCommandMagic && outputs.header.node_cmd == 1U`，App 会清空底盘/云台指令，延时 `20 ms` 后直接触发 `ppor_sw_reset()` 软复位回到 Bootloader。

---

## 二、当前存在的问题（为什么上位机权限过大）

1. **Bootloader 没有自主启动超时，完全听命于上位机**
   - 上电后 Bootloader 会无限等待上位机建立 EtherCAT OP 连接并下发 `JumpApp`。只要不接上位机，车端永远停在 Bootloader 无法自主进 App。
2. **App 无条件响应 `node_cmd == 1U` 重启进 Bootloader**
   - 在 `trd_ecat.cpp` 中，只要 `operational` 且收到 `node_cmd == 1U`，App 就立刻停机并复位进 Bootloader，**没有状态/安全门禁**（如未校验机器人是否处于失能/安全态、是否有本地调试锁）。
3. **手动烧录的调试固件会被上位机直接覆盖**
   - 即使 Bootloader 通过“非 `Trial` 态 CRC 不匹配放行”让手动烧录的固件跑起来了，一旦连上上位机，上位机检测到版本/CRC 与目标 Release（如 `v0.1.4`）不一致，就会下发 `node_cmd == 1U` 把板子踢回 Bootloader，再执行 `StartUpdate -> FlashApp` 直接覆写 `slot0`。
4. **Bootloader 端对本地调试与远端 OTA 无隔离**
   - Bootloader 无法区分“当前是本地 JTAG 调试固件”还是“可被上位机覆盖的生产固件”，只要上位机走完 `StartUpdate -> VerifyRx -> FlashApp` 流程，就会无条件替换 `slot0`。

---

## 三、现有的兜底机制

虽然上位机控制权很大，但底层在防变砖和异常恢复上已有以下兜底：

| 场景 | 兜底机制 | 实际效果 |
| :--- | :--- | :--- |
| **新版 App 跑飞 / 死机 / EtherCAT 无法上线** | `Trial` 态跳转前开启 `HPM_EWDG0`（5000 ms），App 必须在进入 OP 后调用 `ConfirmApp()` | 超时未确认触发硬件复位，Bootloader 启动时检测到 `Trial` 态自动执行 `PerformRollback()` 回退旧版 |
| **烧录/交换 `slot0` 过程中断电 (`FlashingApp`)** | 持久化 `FlashingApp` 状态，重启后 `thread_init` 捕获 | 优先尝试从接收区回退旧版；若无有效旧版或回退失败，则 `ResetToIdle()` 清零元数据，允许重新 `StartUpdate`，不会锁死恢复路径 |
| **接收固件过程中断电 (`Receiving`)** | 持久化 `Receiving` 状态，重启后置位 `interrupted_` bit0 | 上位机可读取状态获知中断，并重新 `StartUpdate` 或 `Abort` |
| **开发者手动烧录 `slot0` (`west flash`)** | `HandleJumpApp()` 仅在 `Trial` 态强制校验 `app_crc32` | 在 `Confirmed` / `Idle` / `RolledBack` 态发现 CRC 不匹配时，清空过期 `app_size`/`app_crc32` 后正常跳转 |
| **RxPDO 轮询重放** | `ProcessCommand()` 校验 `magic` 与递增 `cmd_seq` | 同一 `cmd_seq` 在 1 ms 循环内只执行一次，避免重复擦写 Flash |
| **跳转后上位机不重新识别从站** | 跳转前拉动 `phy_reset_gpios` 复位 PHY 5 ms | 强制物理链路断开，迫使上位机在 App 启动后重新扫描枚举 |

---

## 四、后续可改进方向（参考）

1. **给 Bootloader 增加“无上位机/超时自跳转”兜底**：例如上电等待 N 秒仍未进入 OP 且 `slot0` 有效时自动跳转 App，避免脱离上位机无法启动。
2. **App 侧增加 `node_cmd == 1U` 安全门禁**：仅在电机失能/安全停止状态或非调试锁定模式下才允许响应复位进 Bootloader。
3. **上位机自动 OTA 开关 / 调试保护**：上位机增加手动确认或“禁用自动降级/覆盖本地构建”选项，避免本地开发测试时被自动重刷。
