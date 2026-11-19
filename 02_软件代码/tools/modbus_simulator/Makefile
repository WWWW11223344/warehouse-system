# 双从站模拟器构建脚本
#
# ★ 关键：协议层直接链接顶层 ../../protocol/ 的【真实源码】，
#   绝不在这里复制一份 crc16/modbus_codec ——
#   复制出来的副本一旦和真源码分叉，就会出现"模拟器能通、真设备不通"，
#   而且这种问题极难查。
#
# 用法：
#   make            # 构建 modbus_sim
#   make selftest   # 构建并运行自检（不需要串口）
#   make check      # 只做语法/警告检查，不产文件
#   make clean      # 清理
#
# Linux 原生：make
# Windows(MinGW/MSYS2)：make（输出 modbus_sim.exe）

CC      := gcc

# ★ 必须打开 POSIX/GNU 特性宏：
#   sim_common.c 用了 clock_gettime / CLOCK_MONOTONIC / struct timespec / usleep /
#   useconds_t —— 这些在【严格 C99】下是【不暴露】的。
#   只写 -std=c99 会报：
#       error: storage size of 'ts' isn't known
#       error: 'CLOCK_MONOTONIC' undeclared
#       error: 'useconds_t' undeclared
#   （Windows/MinGW 下恰好能编过，所以这个坑只在 Linux 上暴露）
#
#   _POSIX_C_SOURCE=200809L  → clock_gettime / CLOCK_MONOTONIC
#   _DEFAULT_SOURCE          → usleep / useconds_t（BSD 兼容层）
#
#   网关的 CMakeLists.txt 里用的是 -D_GNU_SOURCE -D_POSIX_C_SOURCE=200809L，
#   这里保持一致。
FEATURE_MACROS := -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE

CFLAGS  := -std=c99 -Wall -Wextra -O1 -g $(FEATURE_MACROS)
PROTO_DIR := ../../protocol
INC     := -I$(PROTO_DIR)/include -I.
TARGET  := modbus_sim

SRCS := main.c serial_port.c sim_common.c slave_stm32.c slave_ws231.c fault_inject.c \
        ../../protocol/src/crc16.c ../../protocol/src/modbus_codec.c \
        ../../protocol/src/frame_parser.c ../../protocol/src/ring_buffer.c

# Windows 下 gcc 会自动加 .exe，make 找文件时必须对上名字，否则每次都重编
ifeq ($(OS),Windows_NT)
EXE := .exe
endif

BIN := $(TARGET)$(EXE)

# 自检：不需要串口和硬件，直接喂帧验证两个从站和故障注入
SELFTEST_SRCS := sim_selftest.c sim_common.c slave_stm32.c slave_ws231.c fault_inject.c \
                 ../../protocol/src/crc16.c ../../protocol/src/modbus_codec.c
SELFTEST_BIN  := sim_selftest$(EXE)

all: $(BIN)

# 一步编译到位，不生成中间 .o。
# 为什么不按文件编译成 .o：SRCS 里有 ../../protocol/src/*.c，
# 那样会在 protocol/ 源码树里留下 .o 文件（把公共源码目录搞脏），
# 而且这里只有十来个文件，增量编译没意义。
$(BIN): $(SRCS)
	$(CC) $(CFLAGS) $(INC) -o $@ $(SRCS)

selftest: $(SELFTEST_BIN)
	./$(SELFTEST_BIN)

$(SELFTEST_BIN): $(SELFTEST_SRCS)
	$(CC) $(CFLAGS) $(INC) -o $@ $(SELFTEST_SRCS)

clean:
	rm -f $(TARGET) $(TARGET).exe $(SELFTEST_BIN)

# 语法/警告自检：不产目标文件，快速看有没有编译错误
check:
	$(CC) $(CFLAGS) $(INC) -fsyntax-only $(SRCS) $(SELFTEST_SRCS)

.PHONY: all clean check selftest
