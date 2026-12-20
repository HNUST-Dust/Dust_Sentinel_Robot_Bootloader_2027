# OTA 状态机重写与调试器烧录保护规划

## 1. 背景与目标

当前 Bootloader + 上位机 OTA 流程中，只要上位机检测到下位机版本/CRC 与目标 Release 不一致，就会无条件将下位机踢回 Bootloader 并覆盖 `slot0`，导致开发者通过调试器（`west flash` / JTAG）烧录的本地测试固件被自动覆盖。

本规划旨在通过**引入 `ota_timestamp`（烧录时间戳）+ `ota_version` + `flash_source`（烧录来源）**，实现以下目标：
1. **保护调试器烧录固件**：调试器烧录后，在没有比上次 OTA 更新的 Release 时，上位机识别为调试固件并跳过自动更新。
2. **新 Release 正常协商升级**：当 GitHub 发布比上次 OTA 更晚/更新的 Release 时，上位机与下位机协商进入 Bootloader，将新固件写入 `slot1` 校验通过后再切换至 `slot0`。
3. **保持状态机简洁可控**：精简耦合状态，明确 Bootloader、App、上位机三方边界。

---

## 2. 数据结构规划（`boot_state.hpp`）

> `BootPdoOutputs` 与 `BootPdoInputs` 保持 `256 B` 固定大小不变，利用现有 `reserved` 空间扩展，不影响公共头布局。

### 2.1 新增烧录来源枚举 `FlashSource`
```cpp
enum class FlashSource : uint8_t
{
    Unknown  = 0,  // 初始态/无记录
    Ota      = 1,  // 上位机通过 Bootloader OTA 烧录
    Manual   = 2,  // 调试器手动烧录（Bootloader 检测到 slot0 CRC 变化）
};
```

### 2.2 `PersistentRecord`（状态区 A/B 持久化）
在保留原有 `magic` / `seq` / `state` / `app_valid` / `target_size` / `target_crc32` / `rx_bytes` / `app_size` / `app_crc32` / `old_size` / `old_crc32` / `swap_offset` 的基础上增加：
- `FlashSource flash_source`（占用原 `reserved` 1 字节）：标记当前 `slot0` 固件来源（`Ota` / `Manual`）。
- `uint64_t ota_timestamp`：上位机最近一次成功 OTA 烧录的 Unix 时间戳（调试器烧录时**不清零**，保留上次 OTA 时间供上位机比对）。
- `uint32_t ota_version`：上位机最近一次成功 OTA 烧录的版本号（调试器烧录时**不清零**）。
- `uint32_t blacklist_crc32[2]`（及对应 `blacklist_count` / 环形索引）：长度 2 的**OTA 失败固件黑名单**，记录试运行卡死被回滚的固件 CRC32，防止重复下发同一有问题的固件。

### 2.3 `BootError` 扩展
在现有错误码基础上新增：
- `Blacklisted`：目标固件命中黑名单，拒绝 `StartUpdate`。
- `NoBackupSlot`：当前没有已确认可回退的保底固件，拒绝危险覆盖。

### 2.3 `BootPdoOutputs`（上位机 -> Bootloader，256 B）
利用末尾 `reserved1[8]`：
- `uint64_t ota_timestamp`（原 `reserved1[8]` 位置）：上位机在 `StartUpdate`（或 `FlashApp`）时下发当前烧录时间戳；`StartUpdate` 的 `target_version` 可复用或后续按需扩展。

### 2.4 `BootPdoInputs`（Bootloader -> 上位机，256 B）与 App TxPDO
在 `reserved[227]` 中分配：
- `FlashSource flash_source`
- `uint64_t ota_timestamp`
- `uint32_t ota_version`

`sentinel` App 侧的 TxPDO（[trd_ecat.cpp](file:///e:/Zephyr/projects/sentinel/project/thread/ecat/trd_ecat.cpp)）同步从 `boot_confirm_` 读取并上报 `flash_source`、`ota_timestamp`、`ota_version`（连同现有的 `APP_FW_VERSION`、`APP_GIT_HASH`）。

---

## 3. 核心交互流程

```mermaid
flowchart TD
    A["上电复位"] --> B["Bootloader 读取状态区"]
    B --> C{"slot0 CRC == app_crc32 ?"}
    C -- "一致" --> D["保持 flash_source 不变"]
    C -- "不一致 (非 Trial 态)" --> E["判定为调试器烧录: flash_source = Manual<br/>保留 ota_timestamp / ota_version 不清零<br/>清空过期 app_size / app_crc32"]
    D --> F["等待/接收 JumpApp 跳转 slot0"]
    E --> F
    F --> G["App 启动并上报 TxPDO<br/>(fw_version, git_hash, flash_source, ota_timestamp)"]
    G --> H{"上位机版本对比"}
    H -- "一致" --> I["正常运行，不升级"]
    H -- "不一致且 flash_source == Manual<br/>且无更新 Release (release_time <= ota_timestamp)" --> J["跳过自动 OTA，保护调试固件"]
    H -- "有更新 Release (release_time > ota_timestamp)<br/>或用户手动强制更新" --> K["上位机下发 node_cmd=1 进 Bootloader<br/>StartUpdate(新时间戳) -> WriteChunk(slot1) -> VerifyRx -> FlashApp(切换) -> JumpApp"]
```

---

## 4. 三方职责与状态机规则

### 4.1 Bootloader 职责
1. **调试器烧录识别与看门狗策略**：
   - `west flash` 烧录完成后会自动复位进入 Bootloader。
   - Bootloader 在跳转前校验 `slot0` CRC32 与 `record_.app_crc32`；若不一致（非 `Trial` 态），将 `record_.flash_source` 置为 `FlashSource::Manual`，清空过期 `app_size` / `app_crc32`，**保留 `ota_timestamp` 与 `ota_version` 不变**并保存状态区，随后正常跳转（调试固件允许开启看门狗）。
   - 若调试器固件（`Manual`）在运行中卡死触发看门狗复位回到 Bootloader：**不执行回滚、不拉黑**，直接停在 Bootloader 等待开发者介入。
2. **OTA 烧录写入与双区底线（写入 `slot1` 校验后切换）**：
   - `StartUpdate` 接收上位机下发的 `target_size`、`target_crc32`、`ota_timestamp`：
     - **黑名单拦截**：若 `target_crc32` 命中 `blacklist_crc32[2]`，直接拒绝并上报 `BootError::Blacklisted`。
     - **双区安全底线**：确保两个区中至少保留一个已确认可正常运行的保底固件，禁止在无有效保底固件时把两个区都覆盖为未验证固件。
   - `WriteChunk` 写入 `slot1`（接收区），`VerifyRx` 校验整包 CRC32。
   - `FlashApp` 通过 `scratch` 交换写入 `slot0`（旧版保留在 `slot1`），成功后置 `flash_source = FlashSource::Ota`，保存新的 `ota_timestamp` / `app_crc32` / `app_size`，进入 `Trial`。
3. **OTA 试运行失败回滚与拉黑**：
   - `Trial` 态带 `5000 ms` 硬件看门狗跳转；若未在超时前被 App 确认为 `Confirmed` 而复位回 Bootloader：
     - 将失败的 `target_crc32` 写入长度 2 的 `blacklist_crc32`；
     - 通过 TxPDO 告知上位机新固件异常并执行 `PerformRollback()` 回滚到上一个正常固件。
4. **跳转前必检与“无正常固件”兜底**：
   - 每次 `JumpApp` 跳转前检查目标固件是否可执行（非空、校验合法、未在黑名单）。
   - 若两个区均无可执行正常固件：串口日志报错 + TxPDO 上报上位机 `NoValidApp`（无正常固件），**停在 Bootloader，不允许上位机擅自寻找其他固件自动重刷**，必须由人工介入。
5. **固件校验与精确错误原因上报**：
   - 接收与烧录全流程先校验再切换，任何一步失败均通过 TxPDO 的 `last_error` 向上位机明确上报具体原因（`SizeInvalid` / `OffsetMismatch` / `CrcMismatch` / `Blacklisted` / `NoBackupSlot` / `FlashError` / `RevertFailed` / `InvalidState` / `NoValidApp`），并在串口打印对应日志。
   - 若 `FlashApp` 阶段一直写不进新固件，触发 `PerformRollback()` 切回旧固件继续运行。
6. **状态区异常与既有错误处理**：
   - 若双页状态均损坏/不可恢复：若为 OTA 流程/模式，上报上位机请求重新更新最新固件；若为调试器模式，停在 Bootloader 等待程序员重新烧录。
   - 其余底层校验（分片顺序偏移与长度检查、EtherCAT `Op` + `link_up` + `cmd_seq` 去重、`Receiving`/`FlashingApp` 中断断点标记、空槽与分区大小边界检查）沿用现有成熟逻辑。

### 4.2 App（`sentinel`）职责
1. 启动后从 `boot_confirm_` 读取持久化记录中的 `flash_source`、`ota_timestamp`、`ota_version`；若 Bootloader 开启了硬件看门狗（`Trial` 态或 `Manual` 调试固件开启看门狗时），`BootConfirm::Init()` 与主循环同步负责喂狗。
2. 在 EtherCAT TxPDO 中持续上报上述字段与编译期注入的 `APP_FW_VERSION` / `APP_GIT_HASH`。
3. 进入 `AlState::Op` 后完成 `ConfirmApp()`（若处于 `Trial` 态）。

### 4.3 上位机职责
1. **本地记录**：每次成功完成某设备的 OTA 烧录后，上位机本地记录该设备的烧录时间 `ota_timestamp` 与版本号。
2. **连接协商判断**：
   - **情况 A（版本/hash 一致）**：无需升级，正常运行。
   - **情况 B（版本/hash 不一致，且 `flash_source == Manual` 或 `ota_timestamp` 未变，且当前最新 Release 发布时间 `<= ota_timestamp`）**：判定为本地调试器烧录且暂无新 Release，**跳过自动 OTA，不允许覆盖**。
   - **情况 C（GitHub 存在更新的 Release，发布时间 `> ota_timestamp` 或版本高于上次 OTA）**：与下位机协商下发 `node_cmd == 1U` 进入 Bootloader，携带新时间戳执行 `StartUpdate -> WriteChunk -> VerifyRx -> FlashApp -> JumpApp`。
   - **情况 D（人工强制更新）**：提供手动“强制刷写”选项，忽略 `Manual` 标记直接执行 OTA。

---

## 5. 改造文件清单

1. **`bootloader` 仓库**：
   - `topic/boot_state/boot_state.hpp`：新增 `FlashSource` 枚举，扩展 `PersistentRecord`、`BootPdoOutputs`、`BootPdoInputs`。
   - `project/thread/boot/trd_boot.cpp`：
     - `HandleStartUpdate()` 保存上位机下发的 `ota_timestamp`。
     - `HandleFlashApp()` 成功后设置 `flash_source = FlashSource::Ota`。
     - `HandleJumpApp()` 检测到 `slot0` CRC 不匹配时设置 `flash_source = FlashSource::Manual`（保留 `ota_timestamp`）。
     - `RefreshInputsSnapshot()` 上报 `flash_source` 与 `ota_timestamp`。
2. **`sentinel` 仓库**：
   - `modules/boot_confirm/boot_confirm.hpp` / `.cpp`：读取并暴露 `flash_source`、`ota_timestamp`。
   - `project/thread/ecat/trd_ecat.cpp`（及对应 TxPDO topic 定义）：在 TxPDO 中上报 `flash_source` 与 `ota_timestamp`。
3. **上位机工程**：
   - 解析新 TxPDO 字段，记录本地烧录时间，按上述规则实现“调试固件跳过 / 新 Release 触发升级 / 手动强制更新”。
