/**
 * @file boot_flash.hpp
 * @author qingyu
 * @brief Bootloader Flash 分区读写、双页 Ping-Pong 状态存取与 scratch 交换/回退
 * @version 0.2
 * @date 2026-12-18
 *
 * @copyright Copyright (c) 2026
 */

#pragma once

#include <cstdint>

#include "boot_state.hpp"

namespace boot::flash {

/**
 * @brief 双页 Ping-Pong 状态页管理
 */
class StateStore final
{
public:
    bool Load(topic::boot_state::PersistentRecord& out);    // 加载 seq 最大且 CRC 合法的状态记录
    bool Save(topic::boot_state::PersistentRecord& record); // 递增 seq 并写入备用状态页

private:
    static bool     ReadPage(uint8_t area_id, topic::boot_state::PersistentRecord& out);           // 读取并校验单页状态
    static bool     WritePage(uint8_t area_id, const topic::boot_state::PersistentRecord& record); // 擦除并写入单页状态
    static uint32_t CalcCrc(const topic::boot_state::PersistentRecord& record);                    // 计算记录 CRC32

    uint8_t active_page_ = 0;   // 当前有效页索引：0=state_a, 1=state_b
};

/**
 * @brief 固件接收区 / 正常区 Flash 管理、scratch 交换与回退
 */
class FlashManager final
{
public:
    static constexpr uint32_t kSectorSize = 4096;

    bool     Init();                                                              // 读取正常区/接收区/scratch 分区信息
    uint32_t MaxSlotSize()     const { return rx_slot_size_; }                    // 接收区最大可容纳字节数
    uint32_t AppEntryAddress() const { return app_xip_addr_; }                    // 正常区 XIP 启动地址

    bool IsAppSlotNotEmpty() const;                                               // 检查正常区首字是否非空
    bool BeginRx(uint32_t total_size);                                            // 校验目标大小并重置擦除进度
    bool WriteRxChunk(uint32_t offset, const uint8_t* data, uint16_t len);        // 按需擦除扇区并写入接收区
    bool VerifyRx(uint32_t size, uint32_t expected_crc32) const;                  // 回读接收区并校验整包 CRC32
    bool VerifyApp(uint32_t size, uint32_t expected_crc32) const;                 // 回读正常区并校验整包 CRC32

    bool SwapRxAndApp(topic::boot_state::PersistentRecord& record, StateStore& store); // 通过 scratch 交换正常区与接收区
    bool RevertAppFromRx(uint32_t old_size, uint32_t old_crc32);                       // 从接收区恢复旧版固件到正常区

private:
    bool EnsureRxSectorErased(uint32_t offset, uint16_t len);                           // 跨扇区写入前按 4 KiB 擦除
    bool VerifyAreaCrc(uint8_t area_id, uint32_t size, uint32_t expected_crc32) const;  // 分块回读指定分区并校验 CRC32
    bool CopyBlock(uint8_t dst_id, uint32_t dst_off, uint8_t src_id, uint32_t src_off, uint32_t len); // 擦写并拷贝连续扇区

    uint32_t app_slot_size_ = 0;
    uint32_t rx_slot_size_  = 0;
    uint32_t scratch_size_  = 0;
    uint32_t app_xip_addr_  = 0;
    uint32_t erased_rx_end_ = 0;   // 已擦除到的接收区末尾偏移
};

} // namespace boot::flash
