/**
 * @file boot_flash.cpp
 * @author qingyu
 * @brief Bootloader Flash 分区读写、双页 Ping-Pong 状态存取与 scratch 交换/回退实现
 * @version 0.2
 * @date 2026-12-18
 *
 * @copyright Copyright (c) 2026
 */

#include "boot_flash.hpp"
#include "log.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <zephyr/devicetree.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/crc.h>

namespace boot::flash {

namespace {

constexpr uint8_t kStateAreaA  = FIXED_PARTITION_ID(boot_state_a_partition);
constexpr uint8_t kStateAreaB  = FIXED_PARTITION_ID(boot_state_b_partition);
constexpr uint8_t kAppArea     = FIXED_PARTITION_ID(slot0_partition);
constexpr uint8_t kRxArea      = FIXED_PARTITION_ID(slot1_partition);
constexpr uint8_t kScratchArea = FIXED_PARTITION_ID(scratch_partition);

constexpr uint32_t kFlashBaseAddr = DT_REG_ADDR(DT_CHOSEN(zephyr_flash));
constexpr uint32_t kAppSlotOffset = FIXED_PARTITION_OFFSET(slot0_partition);

/**
 * @brief 将长度向上对齐到 4 KiB 扇区边界
 */
uint32_t AlignUpSector(uint32_t val)
{
    return (val + FlashManager::kSectorSize - 1U) & ~(FlashManager::kSectorSize - 1U);
}

} // namespace

/**
 * @brief 计算持久化记录除 record_crc32 外的 IEEE CRC32
 */
uint32_t StateStore::CalcCrc(const topic::boot_state::PersistentRecord& record)
{
    return crc32_ieee(reinterpret_cast<const uint8_t*>(&record),
                      offsetof(topic::boot_state::PersistentRecord, record_crc32));
}

/**
 * @brief 读取并校验单页状态记录（magic + CRC32）
 */
bool StateStore::ReadPage(uint8_t area_id, topic::boot_state::PersistentRecord& out)
{
    const struct flash_area* fa = nullptr;
    if (flash_area_open(area_id, &fa) != 0) {
        return false;
    }

    const int rc = flash_area_read(fa, 0, &out, sizeof(out));
    flash_area_close(fa);
    if (rc != 0 || out.magic != topic::boot_state::kStateMagic) {
        return false;
    }

    return out.record_crc32 == CalcCrc(out);
}

/**
 * @brief 擦除并写入单页状态记录
 */
bool StateStore::WritePage(uint8_t area_id, const topic::boot_state::PersistentRecord& record)
{
    const struct flash_area* fa = nullptr;
    if (flash_area_open(area_id, &fa) != 0) {
        return false;
    }

    int rc = flash_area_erase(fa, 0, FlashManager::kSectorSize);
    if (rc == 0) {
        rc = flash_area_write(fa, 0, &record, sizeof(record));
    }

    flash_area_close(fa);
    return rc == 0;
}

/**
 * @brief 从双页状态区加载 seq 最大且校验通过的记录
 */
bool StateStore::Load(topic::boot_state::PersistentRecord& out)
{
    topic::boot_state::PersistentRecord rec_a {};
    topic::boot_state::PersistentRecord rec_b {};

    const bool valid_a = ReadPage(kStateAreaA, rec_a);
    const bool valid_b = ReadPage(kStateAreaB, rec_b);

    if (valid_a && valid_b) {
        if (rec_b.seq >= rec_a.seq) {
            out = rec_b;
            active_page_ = 1;
        } else {
            out = rec_a;
            active_page_ = 0;
        }
        return true;
    }

    if (valid_a) {
        out = rec_a;
        active_page_ = 0;
        return true;
    }

    if (valid_b) {
        out = rec_b;
        active_page_ = 1;
        return true;
    }

    out = {};
    out.magic = topic::boot_state::kStateMagic;
    out.state = topic::boot_state::BootState::Idle;
    active_page_ = 0;
    return false;
}

/**
 * @brief 递增 seq 并轮流写入备用状态页，防止写状态时掉电丢失
 */
bool StateStore::Save(topic::boot_state::PersistentRecord& record)
{
    const uint8_t next_page = (active_page_ == 0U) ? 1U : 0U;
    const uint8_t target_id = (next_page == 0U) ? kStateAreaA : kStateAreaB;

    record.magic = topic::boot_state::kStateMagic;
    record.seq += 1U;
    record.record_crc32 = CalcCrc(record);

    if (!WritePage(target_id, record)) {
        return false;
    }

    active_page_ = next_page;
    return true;
}

/**
 * @brief 初始化正常区、接收区与 scratch 分区信息
 * @return true=分区全部打开成功
 */
bool FlashManager::Init()
{
    const struct flash_area* fa = nullptr;

    if (flash_area_open(kAppArea, &fa) != 0) {
        return false;
    }
    app_slot_size_ = static_cast<uint32_t>(fa->fa_size);
    flash_area_close(fa);

    if (flash_area_open(kRxArea, &fa) != 0) {
        return false;
    }
    rx_slot_size_ = static_cast<uint32_t>(fa->fa_size);
    flash_area_close(fa);

    if (flash_area_open(kScratchArea, &fa) != 0) {
        return false;
    }
    scratch_size_ = static_cast<uint32_t>(fa->fa_size);
    flash_area_close(fa);

    app_xip_addr_  = kFlashBaseAddr + kAppSlotOffset;
    erased_rx_end_ = 0;
    return scratch_size_ >= kSectorSize;
}

/**
 * @brief 检查正常区首字是否非空（非全 0xFF / 0x00）
 * @return true=存在非空固件头
 */
bool FlashManager::IsAppSlotNotEmpty() const
{
    const struct flash_area* fa = nullptr;
    if (flash_area_open(kAppArea, &fa) != 0) {
        return false;
    }

    uint32_t first_word = 0;
    const int rc = flash_area_read(fa, 0, &first_word, sizeof(first_word));
    flash_area_close(fa);

    if (rc != 0) {
        return false;
    }

    return first_word != 0xFFFFFFFFU && first_word != 0x00000000U;
}

/**
 * @brief 校验目标固件长度并重置接收区流式擦除进度
 * @param total_size 目标固件总字节数
 * @return true=尺寸合法
 */
bool FlashManager::BeginRx(uint32_t total_size)
{
    if (total_size == 0U || total_size > rx_slot_size_ || total_size > app_slot_size_) {
        return false;
    }
    erased_rx_end_ = 0;
    return true;
}

/**
 * @brief 跨扇区写入前按 4 KiB 对齐擦除接收区
 */
bool FlashManager::EnsureRxSectorErased(uint32_t offset, uint16_t len)
{
    const uint32_t end_needed = offset + len;
    if (end_needed <= erased_rx_end_) {
        return true;
    }

    const struct flash_area* fa = nullptr;
    if (flash_area_open(kRxArea, &fa) != 0) {
        return false;
    }

    const uint32_t erase_to  = std::min(AlignUpSector(end_needed), rx_slot_size_);
    const uint32_t erase_len = erase_to - erased_rx_end_;
    const int rc = flash_area_erase(fa, erased_rx_end_, erase_len);
    flash_area_close(fa);

    if (rc != 0) {
        return false;
    }

    erased_rx_end_ = erase_to;
    return true;
}

/**
 * @brief 按需擦除扇区并将固件分片写入接收区
 */
bool FlashManager::WriteRxChunk(uint32_t offset, const uint8_t* data, uint16_t len)
{
    if (data == nullptr || len == 0U || (offset + len) > rx_slot_size_) {
        return false;
    }

    if (!EnsureRxSectorErased(offset, len)) {
        return false;
    }

    const struct flash_area* fa = nullptr;
    if (flash_area_open(kRxArea, &fa) != 0) {
        return false;
    }

    const int rc = flash_area_write(fa, offset, data, len);
    flash_area_close(fa);
    return rc == 0;
}

/**
 * @brief 分块回读指定 Flash 分区并校验整包 IEEE CRC32
 */
bool FlashManager::VerifyAreaCrc(uint8_t area_id, uint32_t size, uint32_t expected_crc32) const
{
    if (size == 0U) {
        return false;
    }

    const struct flash_area* fa = nullptr;
    if (flash_area_open(area_id, &fa) != 0) {
        return false;
    }

    if (size > fa->fa_size) {
        flash_area_close(fa);
        return false;
    }

    uint8_t buf[256] {};
    uint32_t crc = 0;
    uint32_t pos = 0;

    while (pos < size) 
	{
        const uint32_t chunk = std::min<uint32_t>(sizeof(buf), size - pos);
        if (flash_area_read(fa, pos, buf, chunk) != 0) 
		{
            flash_area_close(fa);
            return false;
        }
        crc = crc32_ieee_update(crc, buf, chunk);
        pos += chunk;
    }

    flash_area_close(fa);
    if (crc != expected_crc32) {
        DUST_LOG_ERR("boot: verify area=%u size=0x%x actual_crc=0x%08x expected=0x%08x",
                     static_cast<unsigned>(area_id), static_cast<unsigned>(size),
                     static_cast<unsigned>(crc), static_cast<unsigned>(expected_crc32));
    }
    return crc == expected_crc32;
}

/**
 * @brief 回读接收区并校验整包 CRC32
 */
bool FlashManager::VerifyRx(uint32_t size, uint32_t expected_crc32) const
{
    return VerifyAreaCrc(kRxArea, size, expected_crc32);
}

/**
 * @brief 回读正常区并校验整包 CRC32
 */
bool FlashManager::VerifyApp(uint32_t size, uint32_t expected_crc32) const
{
    return VerifyAreaCrc(kAppArea, size, expected_crc32);
}

/**
 * @brief 擦除目标区指定块并从源区拷贝数据（块长需按扇区对齐）
 */
bool FlashManager::CopyBlock(uint8_t dst_id, uint32_t dst_off, uint8_t src_id, uint32_t src_off, uint32_t len)
{
    const struct flash_area* src_fa = nullptr;
    const struct flash_area* dst_fa = nullptr;

    if (flash_area_open(src_id, &src_fa) != 0) {
        DUST_LOG_ERR("boot: CopyBlock open src=%u failed", static_cast<unsigned>(src_id));
        return false;
    }
    if (flash_area_open(dst_id, &dst_fa) != 0) {
        DUST_LOG_ERR("boot: CopyBlock open dst=%u failed", static_cast<unsigned>(dst_id));
        flash_area_close(src_fa);
        return false;
    }

    const uint32_t erase_len = AlignUpSector(len);
    int rc = flash_area_erase(dst_fa, dst_off, erase_len);
    if (rc != 0) {
        DUST_LOG_ERR("boot: CopyBlock erase dst=%u off=0x%x len=0x%x rc=%d",
                     static_cast<unsigned>(dst_id), static_cast<unsigned>(dst_off),
                     static_cast<unsigned>(erase_len), rc);
        flash_area_close(dst_fa);
        flash_area_close(src_fa);
        return false;
    }

    bool ok = true;
    uint8_t buf[256] {};

    for (uint32_t pos = 0; pos < len && ok; pos += sizeof(buf)) 
	{
        const uint32_t chunk = std::min<uint32_t>(sizeof(buf), len - pos);
        rc = flash_area_read(src_fa, src_off + pos, buf, chunk);
        if (rc != 0) {
            DUST_LOG_ERR("boot: CopyBlock read src=%u off=0x%x rc=%d",
                         static_cast<unsigned>(src_id), static_cast<unsigned>(src_off + pos), rc);
            ok = false;
            break;
        }
        rc = flash_area_write(dst_fa, dst_off + pos, buf, chunk);
        if (rc != 0) {
            DUST_LOG_ERR("boot: CopyBlock write dst=%u off=0x%x rc=%d",
                         static_cast<unsigned>(dst_id), static_cast<unsigned>(dst_off + pos), rc);
            ok = false;
        }
    }

    flash_area_close(dst_fa);
    flash_area_close(src_fa);
    return ok;
}

/**
 * @brief 通过 scratch 分区按块交换正常区（旧版）与接收区（新版），交换后接收区保留旧版用于回退
 * @param record 持久化状态记录（内部保存 swap_offset 进度）
 * @param store  状态持久化管理器
 * @return true=交换完成且正常区校验通过
 */
bool FlashManager::SwapRxAndApp(topic::boot_state::PersistentRecord& record, StateStore& store)
{
    const uint32_t max_bytes = std::max(record.target_size, record.app_size);
    const uint32_t total_swap = AlignUpSector(max_bytes);
    if (total_swap == 0U || total_swap > app_slot_size_ || total_swap > rx_slot_size_) {
        DUST_LOG_ERR("boot: swap invalid size total=0x%x target=0x%x app=0x%x",
                     static_cast<unsigned>(total_swap), static_cast<unsigned>(record.target_size),
                     static_cast<unsigned>(record.app_size));
        return false;
    }

    DUST_LOG_INF("boot: swap begin off=0x%x total=0x%x target=0x%x old=0x%x",
                 static_cast<unsigned>(record.swap_offset), static_cast<unsigned>(total_swap),
                 static_cast<unsigned>(record.target_size), static_cast<unsigned>(record.old_size));

    while (record.swap_offset < total_swap) 
	{
        const uint32_t block_len = std::min(scratch_size_, total_swap - record.swap_offset);

        // 1. 旧版正常区 -> scratch；2. 新版接收区 -> 正常区；3. scratch -> 接收区
        if (!CopyBlock(kScratchArea, 0, kAppArea, record.swap_offset, block_len)) {
            DUST_LOG_ERR("boot: swap step1 app->scratch failed off=0x%x", static_cast<unsigned>(record.swap_offset));
            return false;
        }
        if (!CopyBlock(kAppArea, record.swap_offset, kRxArea, record.swap_offset, block_len)) {
            DUST_LOG_ERR("boot: swap step2 rx->app failed off=0x%x", static_cast<unsigned>(record.swap_offset));
            return false;
        }
        if (!CopyBlock(kRxArea, record.swap_offset, kScratchArea, 0, block_len)) {
            DUST_LOG_ERR("boot: swap step3 scratch->rx failed off=0x%x", static_cast<unsigned>(record.swap_offset));
            return false;
        }

        record.swap_offset += block_len;
        if (!store.Save(record)) {
            DUST_LOG_ERR("boot: swap save state failed off=0x%x", static_cast<unsigned>(record.swap_offset));
            return false;
        }
    }

    if (!VerifyAreaCrc(kAppArea, record.target_size, record.target_crc32)) {
        DUST_LOG_ERR("boot: swap verify app crc failed size=0x%x expected=0x%08x",
                     static_cast<unsigned>(record.target_size), static_cast<unsigned>(record.target_crc32));
        return false;
    }

    if (record.old_size > 0U && !VerifyAreaCrc(kRxArea, record.old_size, record.old_crc32)) {
        DUST_LOG_ERR("boot: swap verify old rx crc failed size=0x%x expected=0x%08x",
                     static_cast<unsigned>(record.old_size), static_cast<unsigned>(record.old_crc32));
        return false;
    }

    return true;
}

/**
 * @brief 试运行失败后，将保留在接收区的旧版固件写回正常区并校验
 * @param old_size  旧版固件字节数
 * @param old_crc32 旧版固件 CRC32
 * @return true=恢复并校验通过
 */
bool FlashManager::RevertAppFromRx(uint32_t old_size, uint32_t old_crc32)
{
    if (old_size == 0U || old_size > app_slot_size_ || old_size > rx_slot_size_) {
        return false;
    }

    if (!VerifyAreaCrc(kRxArea, old_size, old_crc32)) {
        return false;
    }

    if (!CopyBlock(kAppArea, 0, kRxArea, 0, AlignUpSector(old_size))) {
        return false;
    }

    return VerifyAreaCrc(kAppArea, old_size, old_crc32);
}

} // namespace boot::flash
