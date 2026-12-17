cmake_minimum_required(VERSION 3.20.0)

# 当前项目（<用户区>/project）
set(PROJECT_ROOT 	"${CMAKE_CURRENT_SOURCE_DIR}/..")
# 子树（zephyr_user，架构层）
set(ZEPHYR_USER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../zephyr_user")
set(FW_ROOT         "${ZEPHYR_USER_DIR}/framework")
set(MIDLAYER_ROOT   "${ZEPHYR_USER_DIR}/midlayer")
set(BOTTOM_ROOT     "${ZEPHYR_USER_DIR}/zephyr")
# 用户工作区内部目录（用户层，framework 六模块平铺用户区根）
set(APP_ALGORITHM   "${PROJECT_ROOT}/algorithm")
set(APP_CMD         "${PROJECT_ROOT}/cmd")
set(APP_DRIVERS     "${PROJECT_ROOT}/drivers")
set(APP_INIT        "${PROJECT_ROOT}/init")
set(APP_MODULES     "${PROJECT_ROOT}/modules")
set(APP_TOPIC       "${PROJECT_ROOT}/topic")
set(APP_THREAD      "${CMAKE_CURRENT_SOURCE_DIR}/thread")

set(CONFIG_SYM PRJ_MAIN)

# 板级 overlay / conf / board.cmake
if(NOT DEFINED BOARD_CFG)
  	set(BOARD_CFG ${BOARD})
endif()

file(GLOB OVERLAY_FILES  ${CMAKE_CURRENT_SOURCE_DIR}/boards/*/${BOARD_CFG}/${BOARD}.overlay)
if(OVERLAY_FILES)
  	list(POP_FRONT OVERLAY_FILES DTC_OVERLAY_FILE)
endif()

file(GLOB PRJ_CONF_FILES ${CMAKE_CURRENT_SOURCE_DIR}/boards/*/${BOARD_CFG}/${BOARD}.conf)
if(PRJ_CONF_FILES)
  	list(POP_FRONT PRJ_CONF_FILES EXTRA_CONF_FILE)
endif()

file(GLOB BOARD_CMAKE   ${CMAKE_CURRENT_SOURCE_DIR}/boards/*/${BOARD_CFG}/board.cmake)
if(BOARD_CMAKE)
  	include(${BOARD_CMAKE})
endif()

# Zephyr SDK
if(DEFINED ENV{ZEPHYR_SDK_INSTALL_DIR})
  	set(ZEPHYR_SDK_INSTALL_DIR "$ENV{ZEPHYR_SDK_INSTALL_DIR}" CACHE PATH "" FORCE)
else()
  	set(ZEPHYR_SDK_INSTALL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../zephyr-sdk-0.16.8" CACHE PATH "")
endif()

# SDK glue（HPM 平台可选）
if(DEFINED ENV{SDK_GLUE_DIR})
  	set(SDK_GLUE_DIR "$ENV{SDK_GLUE_DIR}")
else()
  	set(SDK_GLUE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../Zephyr_HPMicro/sdk_glue")
endif()
if(DEFINED ENV{SDK_GLUE_USER_DIR})
  	set(SDK_GLUE_USER_DIR "$ENV{SDK_GLUE_USER_DIR}")
else()
  	set(SDK_GLUE_USER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../Zephyr_HPMicro/sdk_glue_user")
endif()

list(APPEND BOARD_ROOT "${BOTTOM_ROOT}")
list(APPEND DTS_ROOT   "${BOTTOM_ROOT}")
list(APPEND DTS_ROOT   "${BOTTOM_ROOT}/dts")
if(EXISTS "${SDK_GLUE_DIR}")
  	list(APPEND BOARD_ROOT "${SDK_GLUE_USER_DIR}")
  	list(APPEND SOC_ROOT   "${SDK_GLUE_USER_DIR}")
  	list(APPEND DTS_ROOT   "${SDK_GLUE_USER_DIR}")
  	list(APPEND DTS_ROOT   "${SDK_GLUE_USER_DIR}/dts")
  	list(APPEND BOARD_ROOT "${SDK_GLUE_DIR}")
  	list(APPEND SOC_ROOT   "${SDK_GLUE_DIR}")
  	list(APPEND DTS_ROOT   "${SDK_GLUE_DIR}")
  	list(APPEND DTS_ROOT   "${SDK_GLUE_DIR}/dts")
endif()

# 外来模块加载
set(ZEPHYR_EXTRA_MODULES
  "${FW_ROOT}"
  "${MIDLAYER_ROOT}"
  "${BOTTOM_ROOT}/platform/cmsis"
  "${BOTTOM_ROOT}/drivers"
)
if(EXISTS "${SDK_GLUE_DIR}")
  list(PREPEND ZEPHYR_EXTRA_MODULES "${SDK_GLUE_DIR}")
endif()
if(EXISTS "${SDK_GLUE_USER_DIR}/zephyr/module.yml")
  list(APPEND ZEPHYR_EXTRA_MODULES "${SDK_GLUE_USER_DIR}")
endif()

foreach(_app IN ITEMS ${APP_ALGORITHM} ${APP_CMD} ${APP_DRIVERS} ${APP_INIT} ${APP_MODULES} ${APP_TOPIC})
  if(EXISTS "${_app}/CMakeLists.txt")
    list(APPEND ZEPHYR_EXTRA_MODULES "${_app}")
  endif()
endforeach()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(bootloader)

if(CONFIG_${CONFIG_SYM})
  	add_subdirectory(${BOTTOM_ROOT}   ${CMAKE_CURRENT_BINARY_DIR}/bottom)
  	add_subdirectory(${MIDLAYER_ROOT} ${CMAKE_CURRENT_BINARY_DIR}/midlayer)
  	add_subdirectory(${FW_ROOT}       ${CMAKE_CURRENT_BINARY_DIR}/framework)
endif()

target_include_directories(app PRIVATE
  	${FW_ROOT}/init
  	${FW_ROOT}/cmd
)

foreach(_dir IN LISTS BOARD_GLOBAL_INCLUDES)
  	zephyr_include_directories(${_dir})
endforeach()
target_compile_options(app PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fno-threadsafe-statics>)

if(CONFIG_${CONFIG_SYM})
  	add_subdirectory(${APP_THREAD})
  	foreach(_app IN ITEMS ${APP_ALGORITHM} ${APP_CMD} ${APP_DRIVERS} ${APP_INIT} ${APP_MODULES} ${APP_TOPIC})
    	if(EXISTS "${_app}/CMakeLists.txt")
      		get_filename_component(_name "${_app}" NAME)
      		add_subdirectory(${_app} ${CMAKE_CURRENT_BINARY_DIR}/${_name})
    	endif()
  	endforeach()
endif()
