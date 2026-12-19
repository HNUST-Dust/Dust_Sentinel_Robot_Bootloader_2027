/**
 * @file boot_jump.cpp
 * @author qingyu
 * @brief RISC-V 关中断清缓存后跳转到正常区 APP（可选启动硬件看门狗）
 * @version 0.2
 * @date 2026-12-18
 *
 * @copyright Copyright (c) 2026
 */

#include "boot_jump.hpp"

#include <zephyr/arch/riscv/csr.h>
#include <zephyr/kernel.h>

extern "C" {

#include "hpm_clock_drv.h"
#include "hpm_dmav2_regs.h"
#include "hpm_ewdg_drv.h"
#include "hpm_l1c_drv.h"
#include "hpm_ppor_drv.h"

}

namespace boot::jump {

namespace {

/**
 * @brief 启动 HPM EWDG0 硬件看门狗用于试运行兜底（超时触发系统复位）
 * @param timeout_ms 超时时间 ms
 */
void StartTrialWatchdog(uint32_t timeout_ms)
{
    clock_add_to_group(clock_watchdog0, 0);
    ppor_reset_mask_set_source_enable(HPM_PPOR, ppor_reset_wdog0);

    ewdg_config_t cfg {};
    ewdg_get_default_config(HPM_EWDG0, &cfg);

    // 必须显式指定总线时钟以匹配 clock_get_frequency(clock_watchdog0)，默认 ext_osc 为 32.768 kHz 会导致超时放大
    cfg.cnt_src_freq                        = clock_get_frequency(clock_watchdog0);
    cfg.ctrl_config.cnt_clk_sel             = ewdg_cnt_clk_src_bus_clk;
    cfg.ctrl_config.use_lowlevel_timeout    = false;
    cfg.ctrl_config.timeout_reset_us        = timeout_ms * 1000U;
    cfg.int_rst_config.enable_timeout_reset = true;
    cfg.enable_watchdog                     = true;

    (void)ewdg_init(HPM_EWDG0, &cfg);
}

} // namespace

/**
 * @brief 关中断、可选启动试运行看门狗、清理 RISC-V 中断与缓存后跳转至正常区
 * @param entry_addr       APP 入口地址
 * @param enable_trial_wdt 是否在跳转前开启硬件看门狗
 * @param wdt_timeout_ms   看门狗超时 ms
 */
[[noreturn]] void JumpToApp(uint32_t entry_addr, bool enable_trial_wdt, uint32_t wdt_timeout_ms)
{
    (void)irq_lock();

    // 停掉 UART0 中断与 HDMA，防止跳转后 DMA 继续往旧 RAM 地址写数据或遗留 ABORT/TC 中断标志
    HPM_UART0->IER        = 0U;
    HPM_HDMA->CHABORT     = 0xFFFFFFFFU;
    for (uint32_t i = 0; i < 32U; ++i) {
        HPM_HDMA->CHCTRL[i].CTRL = 0U;
    }
    HPM_HDMA->DMACTRL     = DMAV2_DMACTRL_RESET_MASK;
    HPM_HDMA->INTHALFSTS  = 0xFFFFFFFFU;
    HPM_HDMA->INTTCSTS    = 0xFFFFFFFFU;
    HPM_HDMA->INTABORTSTS = 0xFFFFFFFFU;
    HPM_HDMA->INTERRSTS   = 0xFFFFFFFFU;

    if (enable_trial_wdt) {
        StartTrialWatchdog(wdt_timeout_ms);
    }

    // 清除 Bootloader 线程栈保护的 PMP 规则，避免 APP 写 RAM/切换中断栈时触发访问异常
    csr_write(pmpcfg0, 0);
    csr_write(pmpcfg1, 0);
    csr_write(pmpcfg2, 0);
    csr_write(pmpcfg3, 0);

    // 屏蔽并清除待处理中断，确保进入 APP 前与启动状态一致
    csr_write(mie, 0);
    csr_write(mip, 0);
    csr_write(mtvec, 0);
    csr_write(mstatus, 0);

    // 刷新 D-Cache，确保刚写入的正常区固件与 RAM 一致（保持 CPU0 在 480 MHz，避免 APP 误触发冷启动时钟预设）
    l1c_dc_flush_all();

    __asm__ volatile("fence" ::: "memory");
    __asm__ volatile("fence.i" ::: "memory");

    using EntryFn = void (*)(void);
    const auto entry = reinterpret_cast<EntryFn>(static_cast<uintptr_t>(entry_addr));
    entry();

    while (true) {
    }
}

} // namespace boot::jump
