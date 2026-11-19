/*==============================================================================
 * tcp_device.c
 *
 * 所属：gateway/ · GEC6818 Linux 网关
 * 阶段：⬜ 二阶段 —— WiFi（ESP32 透传）通道
 * 作用：TCP 接入实现（transport_ops 的一个实例）
 *
 * 【一阶段为什么不接】
 *   一阶段只有一条 RS485 总线，串口就是全部输入输出。
 *   二阶段接 WiFi 时【不需要动主站状态机】：只要按 transport.h 填一张
 *   ops 表（open=connect, recv=read, send=write, close=shutdown），
 *   modbus_master 完全不用改 —— 这正是当初把收发改成函数指针的原因。
 *
 * 【接的时候注意】
 *   TCP 是字节流，同样会粘包/半包，分帧照样交给 protocol/frame_parser.c，
 *   不要因为"TCP 看起来是消息边界"就自己拼帧。
 *
 * TODO: ⬜ 二阶段：TCP Server 监听 8888；与串口在 device_manager 处合流
 *==============================================================================*/

#include "tcp_device.h"


/* ⬜ 二阶段实现：tcp_device_transport_ops / tcp_device_open / 接受连接 */

/* TODO: 在此实现 */
