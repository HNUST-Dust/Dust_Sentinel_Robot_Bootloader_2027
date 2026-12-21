# 上位机 OTA 对接规划与 PDO 布局规范

> 本文档对应 `bootloader` 与 `sentinel` 最新已提交代码，供上位机（Linux / Windows EtherCAT 主站）直接按字节偏移与状态机逻辑开发对接。

---

## 一、PDO 布局（双向固定 256 字节，`#pragma pack(push, 1)` 小端序）

### 1.1 公共枚举定义

- **`NodeMode`（TxPDO 偏移 `+8`，`uint8_t`）**：
  - `1`：`Bootloader`
  - `2`：`App`（`sentinel`）
- **`BootState`（TxPDO 偏移 `+9`，`uint8_t`）**：
  - `0`：`Idle`（空闲，正常区有效）
  - `1`：`Receiving`（正在接收固件到 `slot1`）
  - `2`：`RxVerified`（`slot1` 校验通过）
  - `3`：`FlashingApp`（正在通过 `scratch` 交换写入 `slot0`）
  - `4`：`Trial`（新版带看门狗试运行中）
  - `5`：`Reverting`（正在从 `slot1` 恢复旧版）
  - `6`：`RolledBack`（已自动回退到旧版）
  - `7`：`Confirmed`（新版 App 已确认可用）
- **`BootError`（`uint8_t`）**：
  - `0`：`None`
  - `1`：`NoValidApp`（正常区无有效可执行固件）
  - `2`：`FlashError`（Flash 擦写/交换失败）
  - `3`：`SizeInvalid`（长度越界或为 0）
  - `4`：`OffsetMismatch`（分片偏移不连续）
  - `5`：`CrcMismatch`（CRC32 校验不匹配）
  - `6`：`InvalidState`（当前状态不允许该命令）
  - `7`：`RevertFailed`（回退旧版失败）
  - `8`：`Blacklisted`（命中 2 槽失败黑名单，禁止烧录/跳转）
  - `9`：`NoBackupSlot`（`Trial` 未确认前禁止覆盖备份区）
- **`FlashSource`（`uint8_t`）**：
  - `0`：`Unknown`（初始态/状态丢失）
  - `1`：`Ota`（上位机通过 Bootloader OTA 烧录）
  - `2`：`Manual`（调试器手动烧录，不计入黑名单）

---

### 1.2 Bootloader TxPDO（`BootPdoInputs`，下位机 → 上位机，256 B）

| 偏移 | 长度 | 类型 | 字段名 | 说明 |
| :--- | :--- | :--- | :--- | :--- |
| `+0` | 4 | `uint32_t` | `magic` | 固定 `0x544F4F42`（`"BOOT"`） |
| `+4` | 4 | `uint32_t` | `feedback_seq` | 每次 TxPDO 映射 `+1` |
| `+8` | 1 | `NodeMode` | `node_mode` | 固定 `1`（`Bootloader`） |
| `+9` | 1 | `BootState` | `boot_state` | 当前持久化状态 |
| `+10` | 1 | `BootError` | `last_error` | 最近一次命令/启动错误码 |
| `+11` | 1 | `uint8_t` | `app_valid` | `1`=正常区有可跳转镜像 |
| `+12` | 4 | `uint32_t` | `ack_cmd_seq` | 最近一次已处理的 `cmd_seq` |
| `+16` | 4 | `uint32_t` | `rx_bytes` | `slot1` 已写入字节数 |
| `+20` | 4 | `uint32_t` | `target_size` | 目标固件总字节数 |
| `+24` | 4 | `uint32_t` | `target_crc32` | 目标固件整包 IEEE CRC32 |
| `+28` | 1 | `uint8_t` | `interrupted` | `bit0`=接收被打断，`bit1`=写入被打断，`bit2`=试运行卡死已回退，`bit3`=调试固件看门狗卡死 |
| `+29` | 1 | `FlashSource` | `flash_source` | 当前 `slot0` 固件来源 |
| `+30` | 2 | `uint8_t[2]` | `reserved0` | 对齐保留 |
| `+32` | 8 | `uint64_t` | `ota_timestamp` | 最近一次成功 OTA 的上位机时间戳 |
| `+40` | 216 | `uint8_t[216]` | `reserved` | 保留补齐到 256 B |

---

### 1.3 Bootloader RxPDO（`BootPdoOutputs`，上位机 → 下位机，256 B）

| 偏移 | 长度 | 类型 | 字段名 | 说明 |
| :--- | :--- | :--- | :--- | :--- |
| `+0` | 4 | `uint32_t` | `magic` | 必须为 `0x444D4342`（`"BCMD"`） |
| `+4` | 4 | `uint32_t` | `cmd_seq` | 递增命令序号（`!= 0` 且变化时下位机执行一次） |
| `+8` | 1 | `BootCmd` | `cmd` | `0=None`, `1=JumpApp`, `2=StartUpdate`, `3=WriteChunk`, `4=VerifyRx`, `5=FlashApp`, `6=Abort` |
| `+9` | 1 | `uint8_t` | `reserved0` | 保留 |
| `+10` | 2 | `uint16_t` | `len` | `WriteChunk` 有效字节数（`1..224`） |
| `+12` | 4 | `uint32_t` | `offset` | `WriteChunk` 顺序写入偏移（必须等于 `rx_bytes`） |
| `+16` | 4 | `uint32_t` | `target_size` | `StartUpdate` 目标固件总长度 |
| `+20` | 4 | `uint32_t` | `target_crc32` | `StartUpdate` 目标固件 IEEE CRC32 |
| `+24` | 224 | `uint8_t[224]` | `payload` | `WriteChunk` 固件分片数据 |
| `+248` | 8 | `uint64_t` | `ota_timestamp` | `StartUpdate` 上位机传入的烧录时间戳（Unix 秒/毫秒，全链路统一即可） |

---

### 1.4 App（`sentinel`）PDO 关键偏移（双向 256 B）

**App TxPDO（`PdoInputs`，下位机 → 上位机）**：
- `+0`（4 B）：`magic` = `0x31424450`（`"PDB1"`）
- `+4`（4 B）：`feedback_seq`
- `+8`（1 B）：`node_mode` = `2`（`App`）
- `+9`（1 B）：`boot_state`（`BootState`）
- `+165`（4 B）：`fw_version`（`(dirty<<24) | (major<<16) | (minor<<8) | patch`）
- `+169`（4 B）：`git_hash`（Git 短 hash）
- `+173`（1 B）：`flash_source`（`FlashSource`：`0=Unknown, 1=Ota, 2=Manual`）
- `+174`（8 B）：`ota_timestamp`（`uint64_t`，最近一次成功 OTA 的上位机时间戳）

**App RxPDO（`PdoOutputs`，上位机 → 下位机）**：
- `+0`（4 B）：`magic` = `0x31434D43`（`"CMC1"`）
- `+4`（2 B）：`byte_length` = `256`
- `+11`（1 B）：`node_cmd`（`0`=正常控制，`1`=软复位重启进入 Bootloader）

---

## 二、上位机代码逻辑规划

### 2.1 本地持久化记录
上位机本地（如 JSON / SQLite / 配置文件）为每个从站/项目维护：
- `last_ota_timestamp`（`uint64_t`）：上次上位机成功下发 OTA 烧录时的时间戳（与下发给下位机的值一致，建议统一用 **Unix 秒**）。
- `last_ota_version` / `last_ota_crc32`：上次成功烧录的 Release 版本与 CRC32。

### 2.2 主循环模式识别与协商流程

```cpp
// 伪代码：上位机每轮 EtherCAT OP 态检查
uint8_t node_mode = tx_pdo[8];

if (node_mode == 2 /* NodeMode::App */) {
    HandleAppMode(tx_pdo);
} else if (node_mode == 1 /* NodeMode::Bootloader */) {
    HandleBootloaderMode(tx_pdo);
}
```

#### 分支 A：当前处于 `App` 模式（`node_mode == 2`）
1. 解析 `fw_version`、`git_hash`、`flash_source`（`+173`）、`ota_timestamp`（`+174`）。
2. 与上位机拉取到的 GitHub 最新 Release（记发布时间为 `release_ts`，版本号为 `release_ver`，如 `v0.1.4` -> `0x000104`）对比：
   - **情况 1：版本 & hash 一致**（`fw_version == release_ver && dirty == 0 && git_hash == release_hash`）
     → 无需升级，正常下发底盘/云台控制指令。
   - **情况 2：版本/hash 不一致，且满足以下任一条件**：
     - `flash_source == Manual (2)`，且**没有比下位机 `ota_timestamp` 更新的 Release**（`release_ts <= ota_timestamp`）；
     - → **判定为本地调试器烧录固件，跳过自动 OTA！** 严禁下发 `node_cmd = 1`，允许正常调试/控制。
   - **情况 3：存在更新的 Release**（`release_ts > ota_timestamp`，或人工明确点击“强制更新”）
     → 在 App RxPDO 中设置 `header.magic = 0x31434D43`、`byte_length = 256`、`node_cmd = 1`，触发下位机软复位进入 Bootloader。

#### 分支 B：当前处于 `Bootloader` 模式（`node_mode == 1`）
1. **先检查异常与停机保护（不要直接强刷或强跳）**：
   - 若 `interrupted & 0x08`：**调试器固件看门狗卡死**，告警提示开发者“调试固件异常触发看门狗”，**不要自动 `JumpApp`**，等待人工重烧或显式操作。
   - 若 `last_error == NoValidApp (1)` 或 `app_valid == 0`：当前两区无正常固件，打印/弹窗报错“下位机无正常固件”，**禁止上位机自行找旧固件强刷**，除非人工明确指定新固件并点击刷写。
   - 若 `boot_state == RolledBack (6)` 或 `interrupted & 0x04`：提示“上次 OTA 固件试运行失败，已自动回滚到旧版”。
2. **决定是直接跳转还是执行 OTA**：
   - 若不需要升级且 `app_valid == 1`（且非 `interrupted & 0x08`）→ 下发 `JumpApp`。
   - 若需要升级（有新 Release 且未命中本地已知黑名单 / 或用户强制更新）：按严格顺序执行命令（每发一条，`cmd_seq++`，等待 TxPDO 中 `ack_cmd_seq == cmd_seq`）：
     1. **`StartUpdate`**：填 `target_size`、`target_crc32`（IEEE CRC32）、`ota_timestamp = now_unix_sec`。
        - 若下位机回 `last_error == Blacklisted (8)`：**立即终止 OTA 并拉黑提示**，禁止死循环重试！
        - 若回 `last_error == NoBackupSlot (9)`：说明 `Trial` 未确认，先处理试运行确认或回滚，禁止覆盖备份区。
     2. **`WriteChunk`**：按 `224 B` 分片循环发送，`offset` 从 `0` 严格递增到 `target_size`（仅在 `ack_cmd_seq == cmd_seq && last_error == None` 后发下一片）。
     3. **`VerifyRx`**：等待 `ack_cmd_seq == cmd_seq` 且 `boot_state == RxVerified (2)`；若 `CrcMismatch (5)` 则中止并报错。
     4. **`FlashApp`**：等待交换完成（`boot_state == Trial (4)`）；若失败且下位机回退为 `RolledBack (6)`，记录失败日志并停止。
     5. **`JumpApp`**：发送后等待下位机复位 PHY 断链并重新枚举为 `NodeMode::App`；在 App 中确认 `boot_state == Confirmed (7)` 后，上位机将 `now_unix_sec` 保存到本地 `last_ota_timestamp`。

---

## 三、开发注意点（避坑）

1. **`cmd_seq` 必须严格递增且不为 0**：Bootloader 靠 `cmd_seq != last_cmd_seq` 去重，同一条命令发完要等 `ack_cmd_seq == cmd_seq` 再改 `cmd_seq` 发下一条。
2. **OTA 时间戳单位统一**：推荐统一使用 **Unix 秒级时间戳（`uint64_t`）**，并与 GitHub Release 的 `published_at`（转为 Unix 秒）比较，避免时区或毫秒/秒混用导致 `release_ts > ota_timestamp` 误判。
3. **PHY 断链重枚举**：Bootloader 执行 `JumpApp` 前会拉低 PHY 复位脚 `5 ms` 强制断开网口，上位机看到断线后正常重扫 EtherCAT 从站即可，重连上来后 `node_mode` 会变为 `2`（`App`）。
