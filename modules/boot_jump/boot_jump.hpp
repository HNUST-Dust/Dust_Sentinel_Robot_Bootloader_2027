/**
 * @file boot_jump.hpp
 * @author qingyu
 * @brief RISC-V 跳转到正常区 APP 入口（支持试运行硬件看门狗）
 * @version 0.2
 * @date 2026-12-18
 *
 * @copyright Copyright (c) 2026
 */

#pragma once

#include <cstdint>

namespace boot::jump {

[[noreturn]] void JumpToApp(uint32_t entry_addr, bool enable_trial_wdt, uint32_t wdt_timeout_ms = 5000); // 关中断、可选开看门狗并跳入 APP

} // namespace boot::jump
