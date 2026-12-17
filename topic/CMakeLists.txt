# Bootloader topic 装配

if(CONFIG_DUST_TPC_BOOT_STATE)
	target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/boot_state)
endif()
