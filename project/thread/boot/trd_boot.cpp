/**
 * @file trd_boot.cpp
 * @author qingyu
 * @brief Bootloader 主线程 — 持久化状态机、EtherCAT 固件接收、scratch 交换、看门狗试运行与自动回退
 * @version 0.3
 * @date 2026-12-18
 *
 * @copyright Copyright (c) 2026
 */

#include <cstring>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>

#include "Init_entry.hpp"
#include "boot_flash.hpp"
#include "boot_jump.hpp"
#include "boot_state.hpp"
#include "ecat_hal_hpm.hpp"
#include "ethercat.hpp"
#include "log.hpp"
#include "rtl8201f/phy_rtl8201f.hpp"
#include "thread.hpp"

namespace thread::boot {

using namespace topic::boot_state;

using BootSlave = ::ecat::EthercatSlave<BootPdoOutputs, BootPdoInputs>;

static constexpr uint32_t kTrialWatchdogMs = 5000;

static Thread<4096>                  thread_        {};
static BootSlave                     slave_         {};
static k_timer                       tick_timer_    {};
static k_sem                         tick_sem_      {};

static ::boot::flash::StateStore     state_store_   {};
static ::boot::flash::FlashManager   flash_mgr_     {};

static PersistentRecord              record_        {};
static BootPdoInputs                 inputs_        {};
static BootError                     last_error_    = BootError::None;
static uint8_t                       interrupted_   = 0;       // bit0=接收被打断, bit1=写入被打断, bit2=试运行卡死已回退
static uint32_t                      last_cmd_seq_  = 0;
static uint32_t                      feedback_seq_  = 0;
static bool                          jump_pending_  = false;
static bool                          jump_with_wdt_ = false;

/**
 * @brief 刷新 Bootloader TxPDO 输入快照（供中断上下文映射读取）
 */
static void RefreshInputsSnapshot()
{
    BootPdoInputs snap {};
    snap.magic        = kBootTxMagic;
    snap.feedback_seq = ++feedback_seq_;
    snap.node_mode    = NodeMode::Bootloader;
    snap.boot_state   = record_.state;
    snap.last_error   = last_error_;
    snap.app_valid    = record_.app_valid;
    snap.ack_cmd_seq  = last_cmd_seq_;
    snap.rx_bytes     = record_.rx_bytes;
    snap.target_size  = record_.target_size;
    snap.target_crc32 = record_.target_crc32;
    snap.interrupted  = interrupted_;

    const unsigned int key = irq_lock();
    inputs_ = snap;
    irq_unlock(key);
}

/**
 * @brief EtherCAT TxPDO 映射前回调：拷贝最新状态快照
 * @param tx 待发送的 TxPDO 结构
 */
static void UpdateInputs(BootPdoInputs& tx)
{
    tx = inputs_;
}

/**
 * @brief 1 ms 周期定时器回调：唤醒 Bootloader 主线程
 * @param timer 定时器实例
 */
static void OnTick(k_timer* timer)
{
    (void)timer;
    k_sem_give(&tick_sem_);
}

/**
 * @brief 执行从接收区回退旧版到正常区的恢复流程
 * @return true=回退并校验通过
 */
static bool PerformRollback()
{
    if (record_.old_size == 0U) {
        last_error_       = BootError::RevertFailed;
        record_.app_valid = 0;
        return false;
    }

    record_.state     = BootState::Reverting;
    record_.app_valid = 0;
    (void)state_store_.Save(record_);

    if (!flash_mgr_.RevertAppFromRx(record_.old_size, record_.old_crc32)) {
        last_error_ = BootError::RevertFailed;
        DUST_LOG_ERR("boot: rollback failed!");
        return false;
    }

    record_.app_size  = record_.old_size;
    record_.app_crc32 = record_.old_crc32;
    record_.app_valid = 1;
    record_.state     = BootState::RolledBack;
    interrupted_     |= 0x04U;

    if (!state_store_.Save(record_)) {
        last_error_ = BootError::FlashError;
        return false;
    }

    last_error_ = BootError::None;
    DUST_LOG_WRN("boot: rolled back to previous app (size=%u crc=0x%08x)",
                 static_cast<unsigned>(record_.app_size),
                 static_cast<unsigned>(record_.app_crc32));
    return true;
}

/**
 * @brief 处理 StartUpdate：校验固件长度并持久化 Receiving 状态
 * @param cmd 上位机下行命令
 */
static void HandleStartUpdate(const BootPdoOutputs& cmd)
{
    if (!flash_mgr_.BeginRx(cmd.target_size)) {
        last_error_ = BootError::SizeInvalid;
        DUST_LOG_ERR("boot: invalid fw size=%u", static_cast<unsigned>(cmd.target_size));
        return;
    }

    record_.state        = BootState::Receiving;
    record_.target_size  = cmd.target_size;
    record_.target_crc32 = cmd.target_crc32;
    record_.rx_bytes     = 0;
    record_.swap_offset  = 0;
    interrupted_         = 0;

    if (!state_store_.Save(record_)) {
        last_error_ = BootError::FlashError;
        DUST_LOG_ERR("boot: save state Receiving failed");
        return;
    }

    last_error_ = BootError::None;
    DUST_LOG_INF("boot: start update size=%u crc=0x%08x", static_cast<unsigned>(record_.target_size), static_cast<unsigned>(record_.target_crc32));
}

/**
 * @brief 处理 WriteChunk：按顺序偏移写入接收区
 * @param cmd 上位机下行命令
 */
static void HandleWriteChunk(const BootPdoOutputs& cmd)
{
    if (record_.state != BootState::Receiving) {
        last_error_ = BootError::InvalidState;
        return;
    }
    if (cmd.len == 0U || cmd.len > kChunkMaxData) {
        last_error_ = BootError::SizeInvalid;
        return;
    }
    if (cmd.offset != record_.rx_bytes || (cmd.offset + cmd.len) > record_.target_size) {
        last_error_ = BootError::OffsetMismatch;
        return;
    }

    if (!flash_mgr_.WriteRxChunk(cmd.offset, cmd.payload, cmd.len)) {
        last_error_ = BootError::FlashError;
        return;
    }

    record_.rx_bytes += cmd.len;
    last_error_ = BootError::None;
}

/**
 * @brief 处理 VerifyRx：回读接收区校验整包 CRC32，通过后持久化 RxVerified
 */
static void HandleVerifyRx()
{
    if (record_.state != BootState::Receiving) {
        last_error_ = BootError::InvalidState;
        return;
    }
    if (record_.rx_bytes != record_.target_size) {
        last_error_ = BootError::SizeInvalid;
        return;
    }

    if (!flash_mgr_.VerifyRx(record_.target_size, record_.target_crc32)) {
        last_error_ = BootError::CrcMismatch;
        DUST_LOG_ERR("boot: rx crc mismatch");
        return;
    }

    record_.state = BootState::RxVerified;
    if (!state_store_.Save(record_)) {
        last_error_ = BootError::FlashError;
        return;
    }

    last_error_ = BootError::None;
    DUST_LOG_INF("boot: rx verified ok");
}

static void ResetToIdle()
{
    record_.state       = BootState::Idle;
    record_.rx_bytes    = 0;
    record_.swap_offset = 0;
    record_.app_valid   = 0;
    record_.app_size    = 0;
    record_.app_crc32   = 0;
    record_.old_size    = 0;
    record_.old_crc32   = 0;
    (void)state_store_.Save(record_);
}

/**
 * @brief 处理 FlashApp：通过 scratch 交换将新版换入正常区（旧版保留在接收区），完成后进入 Trial 态
 */
static void HandleFlashApp()
{
    if (record_.state != BootState::RxVerified && record_.state != BootState::FlashingApp) {
        last_error_ = BootError::InvalidState;
        return;
    }

    if (record_.state == BootState::RxVerified) {
        if (record_.app_valid != 0U && record_.app_size > 0U &&
            flash_mgr_.VerifyApp(record_.app_size, record_.app_crc32)) {
            record_.old_size  = record_.app_size;
            record_.old_crc32 = record_.app_crc32;
        } else {
            record_.old_size  = 0;
            record_.old_crc32 = 0;
        }
        record_.swap_offset = 0;
        record_.state       = BootState::FlashingApp;
        record_.app_valid   = 0;

        if (!state_store_.Save(record_)) {
            last_error_ = BootError::FlashError;
            return;
        }
    }

    if (!flash_mgr_.SwapRxAndApp(record_, state_store_)) {
        DUST_LOG_ERR("boot: swap rx/app failed");
        if (record_.old_size > 0U && PerformRollback()) {
            return;
        }
        ResetToIdle();
        last_error_ = BootError::FlashError;
        return;
    }

    record_.app_size  = record_.target_size;
    record_.app_crc32 = record_.target_crc32;
    record_.app_valid = 1;
    record_.state     = BootState::Trial;
    interrupted_      = 0;

    if (!state_store_.Save(record_)) {
        last_error_ = BootError::FlashError;
        return;
    }

    last_error_ = BootError::None;
    DUST_LOG_INF("boot: swap done, ready for trial jump");
}

/**
 * @brief 处理 JumpApp：校验正常区合法性后标记待跳转（Trial 态自动开启硬件看门狗）
 */
static void HandleJumpApp()
{
    if (record_.state == BootState::FlashingApp ||
        record_.state == BootState::Reverting ||
        record_.app_valid == 0U ||
        !flash_mgr_.IsAppSlotNotEmpty()) {
        last_error_ = BootError::NoValidApp;
        DUST_LOG_WRN("boot: jump denied (state=%u app_valid=%u)", static_cast<unsigned>(record_.state), static_cast<unsigned>(record_.app_valid));
        return;
    }

    if (record_.app_size > 0U && !flash_mgr_.VerifyApp(record_.app_size, record_.app_crc32)) {
        if (record_.state == BootState::Trial) 
		{
            last_error_       = BootError::CrcMismatch;
            record_.app_valid = 0;
            DUST_LOG_ERR("boot: trial app crc check failed, jump denied");
            return;
        }
        DUST_LOG_WRN("boot: app crc mismatch (manual flash?), clearing stale crc metadata");
        record_.app_size  = 0;
        record_.app_crc32 = 0;
        (void)state_store_.Save(record_);
    }

    jump_with_wdt_ = (record_.state == BootState::Trial);

    if (!jump_with_wdt_ && record_.state != BootState::Idle) {
        record_.state    = BootState::Idle;
        record_.rx_bytes = 0;
        interrupted_     = 0;
        (void)state_store_.Save(record_);
    }

    last_error_   = BootError::None;
    jump_pending_ = true;
    DUST_LOG_INF("boot: jumping to app @ 0x%08x (trial_wdt=%u)", static_cast<unsigned>(flash_mgr_.AppEntryAddress()), static_cast<unsigned>(jump_with_wdt_));
}

/**
 * @brief 处理 Abort：在正常区有效时放弃未完成接收并回到 Idle
 */
static void HandleAbort()
{
    if (record_.app_valid == 0U ||
        record_.state == BootState::FlashingApp ||
        record_.state == BootState::Reverting) {
        last_error_ = BootError::InvalidState;
        return;
    }

    record_.state    = BootState::Idle;
    record_.rx_bytes = 0;
    interrupted_     = 0;
    if (!state_store_.Save(record_)) {
        last_error_ = BootError::FlashError;
        return;
    }

    last_error_ = BootError::None;
}

/**
 * @brief 校验命令帧魔数与递增序号，按 cmd_seq 去重后派发处理
 * @param cmd 上位机下行 RxPDO
 */
static void ProcessCommand(const BootPdoOutputs& cmd)
{
    if (cmd.magic != kBootRxMagic || cmd.cmd_seq == 0U || cmd.cmd_seq == last_cmd_seq_) {
        return;
    }

    last_cmd_seq_ = cmd.cmd_seq;

    switch (cmd.cmd) {
        case BootCmd::JumpApp:     HandleJumpApp();         break;
        case BootCmd::StartUpdate: HandleStartUpdate(cmd);  break;
        case BootCmd::WriteChunk:  HandleWriteChunk(cmd);   break;
        case BootCmd::VerifyRx:    HandleVerifyRx();        break;
        case BootCmd::FlashApp:    HandleFlashApp();        break;
        case BootCmd::Abort:       HandleAbort();           break;
        case BootCmd::None:
        default:                   break;
    }
}

/**
 * @brief Bootloader 主循环单拍：轮询 EtherCAT、处理命令及执行延迟跳转
 * @param context 未使用
 * @return Continue=继续下一拍
 */
static TaskResult Task(void* context)
{
    (void)context;
    k_sem_take(&tick_sem_, K_FOREVER);

    RefreshInputsSnapshot();

    const unsigned int key = irq_lock();
    slave_.SetInputs(inputs_);
    slave_.Poll();
    const BootPdoOutputs outputs = slave_.Outputs();
    const bool link_up = slave_.IsLinkUp(0);
    irq_unlock(key);

    if (link_up && slave_.State() == AlState::Op) {
        ProcessCommand(outputs);
    }

    if (jump_pending_) {
        k_timer_stop(&tick_timer_);
        k_msleep(20);

        // 复位 PHY 强制断开以太网链路，让上位机立即检测到断线并在 APP 启动后重新枚举
        static const struct gpio_dt_spec phy_rst = GPIO_DT_SPEC_GET(DT_ALIAS(ethercat0), phy_reset_gpios);
        if (gpio_is_ready_dt(&phy_rst)) {
            (void)gpio_pin_configure_dt(&phy_rst, GPIO_OUTPUT_ACTIVE);
        }
        k_msleep(5);

        ::boot::jump::JumpToApp(flash_mgr_.AppEntryAddress(), jump_with_wdt_, kTrialWatchdogMs);
    }

    if (k_sem_count_get(&tick_sem_) > 0) {
        k_sem_reset(&tick_sem_);
    }

    return TaskResult::Continue;
}

/**
 * @brief 初始化 Flash、恢复上次持久化状态（含试运行失败回退）并启动 EtherCAT 从站
 * @return true=成功
 */
bool thread_init()
{
    if (!flash_mgr_.Init()) {
        DUST_LOG_ERR("boot: flash init failed");
        return false;
    }

    const bool has_state     = state_store_.Load(record_);
    const bool app_not_empty = flash_mgr_.IsAppSlotNotEmpty();

    if (!has_state) {
        record_.app_valid = app_not_empty ? 1U : 0U;
    }

	if (record_.state == BootState::Trial || record_.state == BootState::Reverting) 
	{
        DUST_LOG_WRN("boot: trial app did not confirm before reset, reverting...");
        if (!PerformRollback()) {
            ResetToIdle();
        }
    }
	else if (record_.state == BootState::Receiving) 
	{
        interrupted_ |= 0x01U;
        DUST_LOG_WRN("boot: previous RX interrupted (rx_bytes=%u/%u)", static_cast<unsigned>(record_.rx_bytes), static_cast<unsigned>(record_.target_size));
    } 
	else if (record_.state == BootState::FlashingApp) 
	{
        interrupted_ |= 0x02U;
        record_.app_valid = 0U;
        DUST_LOG_ERR("boot: previous swap interrupted! trying rollback...");
		
        if (record_.old_size == 0U || !PerformRollback()) 
		{
            DUST_LOG_ERR("boot: auto rollback failed, reset to Idle for StartUpdate");
            ResetToIdle();
        }
    }

    if (record_.app_valid != 0U && !app_not_empty) {
        record_.app_valid = 0U;
    }

    RefreshInputsSnapshot();

    static ::ecat::EcatEscHpm esc_  {};
    static ::PhyRtl8201f      phy0_ {};
    static ::EcatPhy* const   phys[] { &phy0_, nullptr };

    if (!slave_.Init(&esc_, phys, UpdateInputs)) {
        DUST_LOG_ERR("boot: ecat init failed");
        return false;
    }

    DUST_LOG_INF("boot: ready state=%u app_valid=%u interrupted=0x%x",
                 static_cast<unsigned>(record_.state),
                 static_cast<unsigned>(record_.app_valid),
                 static_cast<unsigned>(interrupted_));
    return true;
}

/**
 * @brief 启动 1 ms 节拍定时器与 Bootloader 线程
 * @return true=成功
 */
bool thread_start()
{
    k_sem_init(&tick_sem_, 0, 1);
    k_timer_init(&tick_timer_, OnTick, nullptr);
    k_timer_start(&tick_timer_, K_MSEC(1), K_MSEC(1));

    thread_.Start(Task, K_NO_WAIT, ThreadPrio::High, nullptr, "boot");
    return true;
}

REGISTER_INIT(thread_init, LateInit, Mid, HaltOnFail, nullptr, "boot_init");
REGISTER_THREAD(thread_start, MidThread, HaltOnFail, "boot_start");

} // namespace thread::boot
