/**
 * @file boot_state.hpp
 * @author qingyu
 * @brief Bootloader 持久化状态与节点模式定义
 * @version 0.1
 * @date 2026-12-17
 */

#pragma once

#include <cstdint>
#include <type_traits>

namespace topic::boot_state {

static constexpr uint32_t kStateMagic = 0x54534244;   // "DBST"

/**
 * @brief 节点当前运行模式（供上位机区分 Bootloader 与 APP）
 */
enum class NodeMode : uint8_t
{
    Bootloader = 1,
    App        = 2,
};

/**
 * @brief 持久化烧录状态
 */
enum class BootState : uint8_t
{
    Idle        = 0,   // 空闲，正常区有效
    Receiving   = 1,   // 正在接收固件到接收区（重启后判定为接收被打断）
    RxVerified  = 2,   // 接收区已收齐并校验通过
    FlashingApp = 3,   // 正在擦写正常区（重启后判定为写正常区被打断，禁止盲跳）
    Completed   = 4,   // 正常区写入并回读校验通过
};

#pragma pack(push, 1)

/**
 * @brief 存入状态区 A/B 的持久化记录（双页 Ping-Pong）
 */
struct PersistentRecord
{
    uint32_t  magic;         // 固定 kStateMagic
    uint32_t  seq;           // 递增序号，取 crc32 合法且 seq 最大的一页
    BootState state;         // 当前持久状态
    uint8_t   app_valid;     // 正常区镜像校验标记（1=有效）
    uint16_t  reserved;
    uint32_t  target_size;   // 目标固件字节数
    uint32_t  target_crc32;  // 目标固件整包 CRC32
    uint32_t  rx_bytes;      // 已写入接收区的字节数
    uint32_t  record_crc32;  // 本记录除 record_crc32 外所有字段的 CRC32
};

#pragma pack(pop)

static_assert(std::is_trivially_copyable_v<PersistentRecord>);

} // namespace topic::boot_state
