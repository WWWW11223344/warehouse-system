# =============================================================================
# GEC6818 交叉编译工具链文件
#
# 用法：
#     cmake -DCMAKE_TOOLCHAIN_FILE=../deploy/cross-toolchain.cmake ..
#     make
#
# 【确认交叉编译器前缀】
#   GEC6818（Cortex-A53，64 位）常见前缀：
#       aarch64-linux-gnu-        （多数新版 SDK）
#       aarch64-none-linux-gnu-   （Linaro）
#       arm-linux-gnueabihf-      （32 位系统）
#   用 `ls /opt/*/bin/*gcc` 看你的 SDK 里是什么，再改下面的 TRIPLE。
# =============================================================================

set(CMAKE_SYSTEM_NAME      Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

# 交叉编译器前缀（按你的 SDK 改这一行）
set(TRIPLE "aarch64-linux-gnu")

# 工具链路径（如果已在 PATH 里可以注释掉）
# set(TOOLCHAIN_ROOT "/opt/gcc-aarch64/bin")
# set(CMAKE_C_COMPILER "${TOOLCHAIN_ROOT}/${TRIPLE}-gcc")

set(CMAKE_C_COMPILER   "${TRIPLE}-gcc")
set(CMAKE_CXX_COMPILER "${TRIPLE}-g++")
set(CMAKE_STRIP        "${TRIPLE}-strip")

# sysroot：板子的根文件系统（如果 SDK 提供了就填，没有就注释）
# set(CMAKE_SYSROOT "/opt/gec6818/sysroot")

# 目标环境里找头文件和库，但不在目标环境里找程序
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

# 优化选项（嵌入式设备优先考虑体积和性能）
set(CMAKE_C_FLAGS_INIT "-O2 -Wall -Wextra")