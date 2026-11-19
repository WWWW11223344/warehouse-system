# =============================================================================
# firmware 构建入口
#
# 一阶段用 Keil，所以这里主要是"提醒 + 单元测试入口"。
# =============================================================================

KEIL_PRJ := apps/baremetal/FreeRTOS.uvprojx
KEIL_EXE := C:/Keil_v5/UV4/UV4.exe
BD       := build
PROTO    := ../protocol

CC      := gcc
CFLAGS  := -std=c99 -Wall -Wextra -I../$(PROTO)/include

.PHONY: all help keil keil-rebuild test clean

all: help

help:
	@echo "firmware 构建方式"
	@echo "  === 固件（Keil）==="
	@echo "    用 Keil 打开 $(KEIL_PRJ) 按 F7"
	@echo "    或：make keil / make keil-rebuild"
	@echo ""
	@echo "  === 协议层单元测试（不需要硬件）==="
	@echo "    make test"

keil:
	@"$(KEIL_EXE)" -b "$(KEIL_PRJ)" -j0 -t warehouse

keil-rebuild:
	@"$(KEIL_EXE)" -r "$(KEIL_PRJ)" -j0 -t warehouse

# 协议层 + 从站逻辑测试（PC 上跑，不需要板子）
test:
	@mkdir -p $(BD)
	@echo "--- CRC ---"
	@$(CC) $(CFLAGS) $(PROTO)/src/crc16.c $(PROTO)/tests/test_crc16.c -o $(BD)/t_crc && $(BD)/t_crc
	@echo "--- 编解码 ---"
	@$(CC) $(CFLAGS) $(PROTO)/src/crc16.c $(PROTO)/src/modbus_codec.c \
	    $(PROTO)/tests/test_modbus_codec.c -o $(BD)/t_codec && $(BD)/t_codec
	@echo "--- 分帧器 ---"
	@$(CC) $(CFLAGS) $(PROTO)/src/crc16.c $(PROTO)/src/modbus_codec.c \
	    $(PROTO)/src/frame_parser.c $(PROTO)/tests/test_frame_parser.c \
	    -o $(BD)/t_fp && $(BD)/t_fp
	@echo "--- 环形缓冲 ---"
	@$(CC) $(CFLAGS) $(PROTO)/src/ring_buffer.c $(PROTO)/tests/test_ring_buffer.c \
	    -o $(BD)/t_rb && $(BD)/t_rb
	@echo "--- 从站逻辑 ---"
	@$(CC) $(CFLAGS) -Isrc/protocol $(PROTO)/src/crc16.c $(PROTO)/src/modbus_codec.c \
	    src/protocol/reg_map.c src/protocol/modbus_slave.c \
	    $(PROTO)/tests/test_modbus_slave_logic.c -o $(BD)/t_slave && $(BD)/t_slave
	@echo ""
	@echo "全部测试通过"

clean:
	@rm -f $(BD)/t_* $(BD)/t_*.exe 2>/dev/null || true
	@echo "已清理测试产物（Keil 的 .o 在 build/obj 下，由 Keil 自己管）"