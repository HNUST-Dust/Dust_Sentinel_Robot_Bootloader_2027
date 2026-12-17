# Bootloader 用户层 modules 装配

if(CONFIG_DUST_MOD_BOOT_FLASH)
	target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/boot_flash/boot_flash.cpp)
	target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/boot_flash)
endif()

if(CONFIG_DUST_MOD_BOOT_JUMP)
	target_sources(app PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}/boot_jump/boot_jump.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/../../../../Zephyr_HPMicro/sdk_env/hpm_sdk/drivers/src/hpm_ewdg_drv.c
	)
	target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/boot_jump)
endif()
