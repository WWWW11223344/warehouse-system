/*==============================================================================
 * reg_map.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 寄存器镜像实现
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/protocol/
 * 作用：寄存器镜像实现
 *
 * 【线程安全说明】
 *   裸机一阶段：主循环单线程访问，不需要保护。
 *   二阶段 FreeRTOS：reg_map 会被 ModbusTask 和 ControlTask 同时访问，
 *   需要在 ipc.c 里加一个互斥量保护（已在文档里标注）。
 *==============================================================================*/

#include "reg_map.h"


/*==============================================================================
 * 寄存器存储
 *
 * 【为什么用普通数组而不是 static 变量】
 *   ① 地址连续，越界检查只需一次比较
 *   ② 便于调试时整体 dump
 *==============================================================================*/
static uint16_t s_regs[REG_MAP_COUNT];

/*==============================================================================
 * 只读寄存器的边界
 *
 * 0x0000 ~ REG_FAN_CMD-1 是只读（状态和采集值）
 * REG_FAN_CMD 及之后是命令区（可写）
 *==============================================================================*/
#define REG_READONLY_END   (REG_FAN_CMD)    /* 0x0008，这个地址开始可写 */


/*==============================================================================
 * 命令标志
 *
 * 【设计：标志 + 值分离】
 *   s_fan_cmd_flag 表示"有新命令待执行"
 *   s_fan_cmd_value 表示"命令内容"
 *   app 层 take 之后 flag 清零，避免同一条命令被执行两次
 *==============================================================================*/
static volatile uint8_t  s_fan_cmd_flag;
static volatile uint8_t  s_fan_cmd_value;
static volatile uint8_t  s_buzzer_cmd_flag;
static volatile uint8_t  s_buzzer_cmd_value;
static volatile uint8_t  s_alarm_reset_flag;
static volatile uint16_t s_seq;


/*==============================================================================
 * 初始化
 *==============================================================================*/
void reg_map_init(void)
{
    for (uint16_t i = 0U; i < REG_MAP_COUNT; i++)
    {
        s_regs[i] = 0U;
    }
    s_fan_cmd_flag      = 0U;
    s_fan_cmd_value     = 0U;
    s_buzzer_cmd_flag   = 0U;
    s_buzzer_cmd_value  = 0U;
    s_alarm_reset_flag  = 0U;
    s_seq               = 0U;
}


/*==============================================================================
 * 读寄存器
 *==============================================================================*/
int reg_map_read(uint16_t addr, uint16_t *value)
{
    if (value == NULL)
    {
        return -1;
    }
    /* ★ 越界检查：Modbus 主站可能问任意地址，绝不能读越界 */
    if (addr >= REG_MAP_COUNT)
    {
        return -1;
    }
    *value = s_regs[addr];
    return 0;
}


/*==============================================================================
 * 写寄存器
 *
 * 返回：0=成功，-1=地址越界，-2=只读
 *==============================================================================*/
int reg_map_write(uint16_t addr, uint16_t value)
{
    /* ---- 边界检查 ---- */
    if (addr >= REG_MAP_COUNT)
    {
        return -1;
    }
    /* ---- 只读区保护 ----
     * 主站写状态寄存器没有意义，直接拒绝（返回 -2）。
     * modbus_slave 会把它翻译成异常码 0x02（地址非法）。 */
    if (addr < REG_READONLY_END)
    {
        return -2;
    }

    /* ---- 按寄存器分别处理 ---- */
    switch (addr)
    {

    case REG_FAN_CMD:
        /* 只接受 0 或 1，其他值当非法（返回 -1 让上层报异常 0x03） */
        if (value > 1U)
        {
            return -1;
        }
        /* ★ 只置标志，不去操作 GPIO —— 真正干活是 app 层的事 */
        s_fan_cmd_value = (uint8_t)value;
        s_fan_cmd_flag  = 1U;
        s_regs[addr]    = value;        /* 镜像也更新，便于主站回读 */
        break;

    case REG_BUZZER_CMD:
        if (value > 1U)
        {
            return -1;
        }
        s_buzzer_cmd_value = (uint8_t)value;
        s_buzzer_cmd_flag  = 1U;
        s_regs[addr]       = value;
        break;

    case REG_ALARM_RESET:
        /* 写任意非零值都算"请求复位告警" */
        if (value != 0U)
        {
            s_alarm_reset_flag = 1U;
        }
        s_regs[addr] = 0U;      /* 读回来永远是 0（自复位语义） */
        break;

    case REG_SEQ:
        /* 主站写入的序号，原样保存，用于诊断 */
        s_seq        = value;
        s_regs[addr] = value;
        break;

    default:
        /* 其他可写寄存器（预留）直接存 */
        s_regs[addr] = value;
        break;
    }

    return 0;
}


/*==============================================================================
 * 提交采集结果（app 层调用）
 *
 * 【为什么把 6 个字段打包成一个函数】
 *   保证一次提交是"原子"的：
 *   主站读 0x0001~0x0005 时，不会读到"光照是新的、温度是旧的"这种半更新状态。
 *   裸机下虽然单线程不会真出问题，但二阶段多任务时会。
 *==============================================================================*/
void reg_map_commit_sensors(uint16_t light, uint16_t presence,
                            int16_t  temp_x10, uint16_t humidity,
                            uint16_t smoke, int status_bits)
{
    s_regs[REG_LIGHT]    = light;
    s_regs[REG_PRESENCE] = presence;
    /* ★ 有符号转无符号存进去，主站按 int16 解析才能拿到负温度 */
    s_regs[REG_TEMP]     = (uint16_t)temp_x10;
    s_regs[REG_HUMIDITY] = humidity;
    s_regs[REG_SMOKE]    = smoke;

    /* 状态位合并：保留已有的风扇/告警位，只更新"采集有效"和"故障"位。
     * 这样 app 层提交采集值时不会把风扇状态覆盖掉。 */
    uint16_t old = s_regs[REG_STATUS];
    uint16_t keep_mask = (uint16_t)(REG_STATUS_FAN_ON | REG_STATUS_ALARM);
    s_regs[REG_STATUS] = (uint16_t)((old & keep_mask) | (uint16_t)status_bits);
}


/*==============================================================================
 * 提交风扇实际状态
 *==============================================================================*/
void reg_map_commit_fan_state(uint8_t on)
{
    s_regs[REG_FAN_STATE] = (on != 0U) ? 1U : 0U;

    /* 同步更新状态寄存器里的风扇位 */
    if (on != 0U)
    {
        s_regs[REG_STATUS] |= REG_STATUS_FAN_ON;
    }
    else
    {
        s_regs[REG_STATUS] &= (uint16_t)(~REG_STATUS_FAN_ON);
    }
}


/*==============================================================================
 * 设置故障码
 *
 * 【注意】只置位不自动清除。清除要靠 app 层判断"故障恢复了"再写 FAULT_NONE。
 *   为什么：故障如果是瞬时的，自动清除会让告警一闪而过，主站可能采样不到。
 *   保持住让主站至少读到一次，是更安全的做法。
 *==============================================================================*/
void reg_map_set_fault(uint16_t fault_code)
{
    s_regs[REG_FAULT_CODE] = fault_code;

    if (fault_code != FAULT_NONE)
    {
        s_regs[REG_STATUS] |= REG_STATUS_FAULT;
    }
    else
    {
        s_regs[REG_STATUS] &= (uint16_t)(~REG_STATUS_FAULT);
    }
}


/*==============================================================================
 * 设置/清除告警位
 *
 * 【语义】on != 0 -> 置 ALARM；on == 0 -> 清 ALARM。
 * 【谁调】app_control.c 的 enter_alarm() / exit_alarm()。
 * 【不要调】sensor_manager —— 烟雾越限只是「进入告警的条件」，
 *   告警状态本身是锁存在 app 层的，只有人工复位才清。
 *==============================================================================*/
void reg_map_set_alarm(uint8_t on)
{
    if (on != 0U)
    {
        s_regs[REG_STATUS] |= REG_STATUS_ALARM;
    }
    else
    {
        s_regs[REG_STATUS] &= (uint16_t)(~REG_STATUS_ALARM);
    }
}


/*==============================================================================
 * 命令取出接口
 *
 * 【模式：take = 读且清】
 *   app 层每轮调一次，取到就执行，取不到就跳过。
 *   清了标志就保证同一条命令不会被执行两次。
 *==============================================================================*/

int reg_map_take_fan_cmd(uint8_t *cmd)
{
    if (cmd == NULL || s_fan_cmd_flag == 0U)
    {
        return 0;
    }
    *cmd = s_fan_cmd_value;
    s_fan_cmd_flag = 0U;        /* ★ 取走就清，防重复执行 */
    return 1;
}

int reg_map_take_buzzer_cmd(uint8_t *cmd)
{
    if (cmd == NULL || s_buzzer_cmd_flag == 0U)
    {
        return 0;
    }
    *cmd = s_buzzer_cmd_value;
    s_buzzer_cmd_flag = 0U;
    return 1;
}

int reg_map_take_alarm_reset(void)
{
    if (s_alarm_reset_flag == 0U)
    {
        return 0;
    }
    s_alarm_reset_flag = 0U;
    return 1;
}

/*----------------------------------------------------------------------------
 * 函数名 : reg_map_get_seq
 * 功能   : 取寄存器区的变化序号
 * 参数   : 无
 * 返回   : 序号（每次写寄存器自增）
 * 说明   : 上位机可用它判断数据是否更新过，省掉重复轮询
 *----------------------------------------------------------------------------*/
uint16_t reg_map_get_seq(void)
{
    return s_seq;
}
