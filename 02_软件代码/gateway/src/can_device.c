/*==============================================================================
 * can_device.c
 *
 * 所属：gateway/ · GEC6818 Linux 网关
 * 阶段：🔷 三阶段 —— SocketCAN 通道
 * 作用：CAN 接入实现（transport_ops 的一个实例）
 *
 * 【三阶段为什么才做】
 *   CAN 与 RS485 的差别不只是"换根线"：CAN 是【面向报文】的，
 *   一帧最多 8 字节数据，Modbus RTU 那种最长 256 字节的 ADU 装不进去。
 *   所以接 CAN 时不能直接复用 Modbus 分帧，要么改走 CANopen，
 *   要么自定义分片重组 —— 这是协议层的工作量，不属于一阶段。
 *
 *   但【上层不受影响】：device_manager 的描述表、rule_engine 的规则
 *   都只认"从站地址 + 寄存器数组"，换传输不改业务。
 *
 * TODO: 🔷 三阶段：socket(PF_CAN) + 报文过滤器
 *==============================================================================*/

#include "can_device.h"


/* 🔷 三阶段实现：can_device_transport_ops / can_open / can_recv / can_send */

/* TODO: 在此实现 */
