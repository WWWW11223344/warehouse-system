# =============================================================================
# 仓储监控网关 · GEC6818（ARM Linux）
#
# 一阶段：单线程事件循环（epoll + timerfd + eventfd）
#   modbus_master 轮询两个从站 -> device_manager 描述表翻译 -> rule_engine
#   -> storage_sqlite 落库 + mqtt_client 上报
#
# 用法：
#   本机编译 + 跑单测：
#       cmake -S . -B build && cmake --build build && ctest --test-dir build
#   交叉编译到板子：
#       cmake -S . -B build-arm -DCMAKE_TOOLCHAIN_FILE=../deploy/cross-toolchain.cmake
#       cmake --build build-arm
# =============================================================================

cmake_minimum_required(VERSION 3.10)
project(warehouse_gateway C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

# 交叉编译时 CMAKE_C_FLAGS_INIT 已经带了 -O2，这里只补警告与硬要求
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(
    -Wall -Wextra
    -Wno-unused-parameter
)

# -----------------------------------------------------------------------------
# Debug 构建的优化选项
#
# ★ 原来写成生成器表达式：$<$<CONFIG:Debug>:-g -O0>
#   在 CMake 3.16 下解析异常（表达式里的空格导致没被展开），
#   报错："cc: error: $<1:-g: No such file or directory"
#   改成按构建类型追加标志，兼容所有 CMake 版本。
# -----------------------------------------------------------------------------
set(CMAKE_C_FLAGS_DEBUG "-g -O0")
set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG")

# _GNU_SOURCE：timerfd_create / eventfd / localtime_r / strdup 等
# _POSIX_C_SOURCE：clock_gettime / sigaction
add_definitions(-D_GNU_SOURCE -D_POSIX_C_SOURCE=200809L)

# -----------------------------------------------------------------------------
# 目录
# -----------------------------------------------------------------------------
set(GW_ROOT   ${CMAKE_CURRENT_SOURCE_DIR})
set(PROJ_ROOT ${GW_ROOT}/..)
set(PROTO_DIR ${PROJ_ROOT}/protocol)

# -----------------------------------------------------------------------------
# protocol/ 静态库
#
# ★ 网关【复用】协议层，不重写：CRC、组帧解帧、分帧、环形缓冲都在这里。
#   这四个源文件是唯一真源，STM32 侧也用同一份。
# -----------------------------------------------------------------------------
add_library(protocol STATIC
    ${PROTO_DIR}/src/crc16.c
    ${PROTO_DIR}/src/modbus_codec.c
    ${PROTO_DIR}/src/frame_parser.c
    ${PROTO_DIR}/src/ring_buffer.c
)
target_include_directories(protocol PUBLIC
    ${PROTO_DIR}/include
    ${GW_ROOT}/include
)

# -----------------------------------------------------------------------------
# 依赖：sqlite3 + libmosquitto + pthread
#
# 顺序：先试 pkg-config（PC 上一般有），找不到再退到裸库名（交叉编译常见，
# 此时库由 sysroot 提供，前缀搜索交给 CMAKE_FIND_ROOT_PATH）。
# -----------------------------------------------------------------------------
find_package(PkgConfig QUIET)

set(GW_EXTRA_LIBS "")

# ---- SQLite3 ----
find_path(SQLITE3_INCLUDE_DIR sqlite3.h)
find_library(SQLITE3_LIBRARY NAMES sqlite3 libsqlite3)
if(SQLITE3_INCLUDE_DIR AND SQLITE3_LIBRARY)
    message(STATUS "sqlite3: ${SQLITE3_LIBRARY}")
    list(APPEND GW_EXTRA_LIBS ${SQLITE3_LIBRARY})
else()
    message(WARNING "找不到 sqlite3，尝试直接用 -lsqlite3（交叉编译时依赖 sysroot）")
    list(APPEND GW_EXTRA_LIBS sqlite3)
endif()

# ---- libmosquitto ----
find_path(MOSQUITTO_INCLUDE_DIR mosquitto.h)
find_library(MOSQUITTO_LIBRARY NAMES mosquitto libmosquitto)
if(MOSQUITTO_INCLUDE_DIR AND MOSQUITTO_LIBRARY)
    message(STATUS "mosquitto: ${MOSQUITTO_LIBRARY}")
    list(APPEND GW_EXTRA_LIBS ${MOSQUITTO_LIBRARY})
else()
    message(WARNING "找不到 libmosquitto，尝试直接用 -lmosquitto")
    list(APPEND GW_EXTRA_LIBS mosquitto)
endif()

find_package(Threads REQUIRED)

# -----------------------------------------------------------------------------
# 网关可执行文件
#
# ⬜ threads.c / tcp_device.c / http_api.c 是二阶段，
# 🔷 can_device.c 是三阶段 —— 【一阶段不参与编译】，
#   加了会把空实现链进来，出现"符号存在但什么也不做"的假象。
# -----------------------------------------------------------------------------
set(GW_SOURCES
    src/main.c
    src/reactor.c
    src/serial_port.c
    src/transport.c
    src/modbus_master.c
    src/device_manager.c
    src/rule_engine.c
    src/storage_sqlite.c
    src/mqtt_client.c
    src/logger.c
    src/health_monitor.c
    src/config.c
)

add_executable(warehouse-gateway ${GW_SOURCES})

target_include_directories(warehouse-gateway PRIVATE
    ${GW_ROOT}/include
    ${GW_ROOT}/src
    ${PROTO_DIR}/include
    ${SQLITE3_INCLUDE_DIR}
    ${MOSQUITTO_INCLUDE_DIR}
)

target_link_libraries(warehouse-gateway PRIVATE
    protocol
    ${GW_EXTRA_LIBS}
    Threads::Threads
    m          # libm：日志里的 double 打印，交叉工具链默认不带
)

# 交叉编译时顺便 strip 一份，方便 scp 到板子
# 注意 $<TARGET_FILE:...> 必须加引号，否则含空格路径会被拆成多个参数
if(CMAKE_C_COMPILER MATCHES "aarch64|arm-")
    add_custom_command(TARGET warehouse-gateway POST_BUILD
        COMMAND "${CMAKE_STRIP}" "$<TARGET_FILE:warehouse-gateway>"
        COMMENT "strip 目标文件")
endif()

# -----------------------------------------------------------------------------
# 单元测试
#
# 只测【不依赖系统调用】的纯逻辑模块：device_manager 与 rule_engine。
# reactor / serial_port / storage / mqtt 需要真硬件或 POSIX 环境，
# 由 tools/scripts/run_tests.sh 在板子或 PC 上跑集成测试。
# -----------------------------------------------------------------------------
enable_testing()

add_executable(test_device_manager
    tests/test_device_manager.c
    src/device_manager.c
    src/logger.c
)
target_include_directories(test_device_manager PRIVATE
    ${GW_ROOT}/include ${GW_ROOT}/src ${PROTO_DIR}/include
    ${PROJ_ROOT}/firmware/src/protocol     # 引 reg_map.h 做交叉校验
)
target_link_libraries(test_device_manager PRIVATE protocol)
add_test(NAME device_manager COMMAND test_device_manager)

add_executable(test_rule_engine
    tests/test_rule_engine.c
    src/rule_engine.c
    src/logger.c
)
target_include_directories(test_rule_engine PRIVATE
    ${GW_ROOT}/include ${GW_ROOT}/src ${PROTO_DIR}/include
)
target_link_libraries(test_rule_engine PRIVATE protocol)
add_test(NAME rule_engine COMMAND test_rule_engine)

# -----------------------------------------------------------------------------
# 安装：板子上 /opt/warehouse-gateway
# -----------------------------------------------------------------------------
install(TARGETS warehouse-gateway RUNTIME DESTINATION bin)
install(FILES ${GW_ROOT}/config/gateway.conf.example
        DESTINATION etc RENAME gateway.conf OPTIONAL)
