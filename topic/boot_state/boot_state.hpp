/**
 * @file boot_state.hpp
 * @author qingyu
 * @brief Bootloader 持久化状态、节点模式与 EtherCAT Boot PDO 定义
 * @version 0.3
 * @date 2026-12-18
 */

#pragma once

#include <cstdint>
#include <type_traits>

namespace topic::boot_state {

static constexpr uint32_t kStateMagic   = 0x54534244;   // "DBST"
static constexpr uint32_t kBootTxMagic  = 0x544F4F42;   // "BOOT"
static constexpr uint32_t kBootRxMagic  = 0x444D4342;   // "BCMD"
static constexpr uint16_t kPdoBytes     = 256;
static constexpr uint16_t kChunkMaxData = 224;

/**
 * @brief 节点当前运行模式（TxPDO 公共头偏移 +8，供上位机区分 Bootloader 与 APP）
 */
enum class NodeMode : uint8_t
{
    Bootloader = 1,
    App        = 2,
};

/**
 * @brief 持久化烧录与试运行状态（TxPDO 公共头偏移 +9）
 */
enum class BootState : uint8_t
{
    Idle        = 0,   					// 空闲，正常区有效
    Receiving   = 1,   					// 正在接收固件到接收区（重启后判定为接收被打断）
    RxVerified  = 2,   					// 接收区已收齐并校验通过
    FlashingApp = 3,   					// 正在通过 scratch 交换写入正常区（重启后判定为写入被打断）
    Trial       = 4,   					// 新版带看门狗试运行中（未确认前重启则自动回退旧版）
    Reverting   = 5,   					// 正在把保留在接收区的旧版恢复回正常区
    RolledBack  = 6,   					// 已自动回退到旧版（等待上位机决定）
    Confirmed   = 7,   					// 新版 APP 已启动并确认可用
};

/**
 * @brief Bootloader 错误码
 */
enum class BootError : uint8_t
{
    None           = 0,    				// 无错误
    NoValidApp     = 1,    				// 正常区无有效可执行固件
    FlashError     = 2,    				// Flash 擦写或交换失败
    SizeInvalid    = 3,    				// 固件长度越界或为 0
    OffsetMismatch = 4,    				// 分片写入偏移不连续
    CrcMismatch    = 5,    				// CRC32 校验不匹配
    InvalidState   = 6,    				// 当前状态不允许执行该命令
    RevertFailed   = 7,    				// 回退旧版固件失败
    Blacklisted    = 8,    				// 目标固件命中黑名单，禁止烧录或跳转
    NoBackupSlot   = 9,    				// 试运行未确认前禁止覆盖保底备份区
};

/**
 * @brief 当前正常区固件烧录来源
 */
enum class FlashSource : uint8_t
{
    Unknown = 0,   						// 初始态或状态丢失
    Ota     = 1,   						// 上位机通过 Bootloader OTA 烧录
    Manual  = 2,   						// 调试器手动烧录（不计入黑名单）
};

/**
 * @brief 上位机下发 Bootloader 命令
 */
enum class BootCmd : uint8_t
{
    None        = 0,
    JumpApp     = 1,   					// 不烧录，校验正常区有效后跳转（Trial 态会自动开看门狗）
    StartUpdate = 2,   					// 开始接收固件（带 target_size, target_crc32）
    WriteChunk  = 3,   					// 写入一块固件分片（offset, len, payload）
    VerifyRx    = 4,   					// 回读校验接收区整包 CRC32
    FlashApp    = 5,   					// 通过 scratch 交换把已校验新版换入正常区（旧版保留在接收区）
    Abort       = 6,   					// 放弃当前未完成的更新，回到 Idle（正常区有效时）
};

#pragma pack(push, 1)

/**
 * @brief 存入状态区 A/B 的持久化记录（双页 Ping-Pong）
 */
struct PersistentRecord
{
    uint32_t    magic;                  // 固定 kStateMagic
    uint32_t    seq;                    // 递增序号，取 crc32 合法且 seq 最大的一页
    BootState   state;                  // 当前持久状态
    uint8_t     app_valid;              // 正常区镜像校验标记（1=有效）
    FlashSource flash_source;           // 当前正常区固件来源
    uint8_t     blacklist_next;         // 黑名单环形写入索引（0/1）
    uint32_t    target_size;            // 待更新目标固件字节数
    uint32_t    target_crc32;           // 待更新目标固件整包 CRC32
    uint32_t    rx_bytes;               // 已写入接收区的字节数
    uint32_t    app_size;               // 当前正常区固件字节数
    uint32_t    app_crc32;              // 当前正常区固件 CRC32
    uint32_t    old_size;               // 交换保留在接收区的旧版固件字节数
    uint32_t    old_crc32;              // 交换保留在接收区的旧版固件 CRC32
    uint32_t    swap_offset;            // scratch 交换已完成偏移
    uint64_t    ota_timestamp;          // 最近一次成功 OTA 的上位机时间戳（调试器烧录不清零）
    uint32_t    blacklist_crc32[2];     // 长度 2 的 OTA 失败固件 CRC32 黑名单（FIFO 覆盖）
    uint32_t    record_crc32;           // 本记录除 record_crc32 外所有字段的 CRC32
};

/**
 * @brief Bootloader RxPDO（上位机 -> Bootloader，256 B）
 */
struct BootPdoOutputs
{
    uint32_t magic;                  	// 必须为 kBootRxMagic ("BCMD")
    uint32_t cmd_seq;                	// 递增命令序号，变化时执行一次
    BootCmd  cmd;                    	// 命令类型
    uint8_t  reserved0;
    uint16_t len;                    	// WriteChunk 有效字节数 (<= kChunkMaxData)
    uint32_t offset;                 	// WriteChunk 写入偏移
    uint32_t target_size;            	// StartUpdate 目标固件总长度
    uint32_t target_crc32;           	// StartUpdate 目标固件整包 CRC32
    uint8_t  payload[kChunkMaxData]; 	// 固件分片数据
    uint64_t ota_timestamp;          	// StartUpdate 上位机下发烧录时间戳
};

/**
 * @brief Bootloader TxPDO（Bootloader -> 上位机，256 B；前 10 B 与 APP 公共头对齐）
 */
struct BootPdoInputs
{
    uint32_t    magic;                 	// +0:  固定 kBootTxMagic ("BOOT")
    uint32_t    feedback_seq;          	// +4:  每次 TxPDO 映射 +1
    NodeMode    node_mode;             	// +8:  固定 NodeMode::Bootloader (1)
    BootState   boot_state;            	// +9:  当前持久化状态
    BootError   last_error;            	// +10: 最近一次错误码
    uint8_t     app_valid;             	// +11: 1=正常区可跳转
    uint32_t    ack_cmd_seq;           	// +12: 最近一次已处理的 cmd_seq
    uint32_t    rx_bytes;              	// +16: 接收区已写字节数
    uint32_t    target_size;           	// +20: 当前/上次目标固件总长度
    uint32_t    target_crc32;          	// +24: 当前/上次目标固件 CRC32
    uint8_t     interrupted;           	// +28: bit0=接收被打断, bit1=写入被打断, bit2=试运行卡死已回退, bit3=调试固件看门狗卡死
    FlashSource flash_source;          	// +29: 当前正常区固件来源
    uint8_t     reserved0[2];          	// +30: 对齐保留
    uint64_t    ota_timestamp;         	// +32: 最近一次成功 OTA 时间戳
    uint8_t     reserved[216];         	// +40..255
};

#pragma pack(pop)

static_assert(std::is_trivially_copyable_v<PersistentRecord>);
static_assert(sizeof(BootPdoOutputs) == kPdoBytes);
static_assert(sizeof(BootPdoInputs)  == kPdoBytes);
static_assert(std::is_trivially_copyable_v<BootPdoOutputs>);
static_assert(std::is_trivially_copyable_v<BootPdoInputs>);

} // namespace topic::boot_state
