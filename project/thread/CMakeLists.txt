# Bootloader 线程装配

if(CONFIG_TRD_BOOT)
	target_sources(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/boot/trd_boot.cpp)
endif()
