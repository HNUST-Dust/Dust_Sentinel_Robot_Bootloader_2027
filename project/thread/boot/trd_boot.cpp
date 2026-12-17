/**
 * @file trd_boot.cpp
 * @author qingyu
 * @brief Bootloader 主线程骨架 — 状态加载、EtherCAT 服务与 APP 跳转
 * @version 0.1
 * @date 2026-12-17
 */

#include <zephyr/kernel.h>

#include "Init_entry.hpp"
#include "boot_state.hpp"
#include "log.hpp"
#include "thread.hpp"

namespace thread::boot {

static Thread<4096> thread_ {};

static TaskResult Task(void* context)
{
    (void)context;
    // TODO: 1. 初始化/轮询 Bootloader EtherCAT（PREOP SDO / 状态上报 / 固件接收）
    // TODO: 2. 校验接收区 -> 写入正常区 -> 关停外设后跳转正常区
    k_msleep(10);
    return TaskResult::Continue;
}

bool thread_init()
{
    // TODO: 读取双页状态区并核实正常区/接收区状态
    DUST_LOG_INF("bootloader init");
    return true;
}

bool thread_start()
{
    thread_.Start(Task, K_NO_WAIT, ThreadPrio::Normal, nullptr, "boot");
    return true;
}

REGISTER_INIT(thread_init, LateInit, Mid, HaltOnFail, nullptr, "boot_init");
REGISTER_THREAD(thread_start, MidThread, HaltOnFail, "boot_start");

} // namespace thread::boot
