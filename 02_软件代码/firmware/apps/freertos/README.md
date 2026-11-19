# apps/freertos/ · 二阶段（FreeRTOS 任务化）

## 与 baremetal 版的关系

**业务代码一行不改，共用 `firmware/src/` 全部内容。**

```
firmware/src/bsp/        ← 两边共用
firmware/src/drivers/    ← 两边共用
firmware/src/protocol/   ← 两边共用
firmware/src/app/        ← 两边共用 ★关键
firmware/apps/baremetal/ ← 一阶段：自己写主循环 + 软件调度器
firmware/apps/freertos/  ← 二阶段：交给内核调度（本目录）
```

**为什么能共用**：一阶段的所有业务函数都写成了**非阻塞**风格（`xxx_step(now_ms)` 只做一次检查就返回）。
所以从 `sched_add(SCHED_100MS, app_control_step, ...)` 换成 `xTaskCreate(task_control, ...)` 就行。

---

## 四个任务

| 任务 | 优先级 | 栈（字） | 周期 | 干什么 |
|---|---:|---:|---:|---|
| `task_modbus` | **4** | 512 | 10ms | Modbus 从站收发（**通信有硬时序，必须最高**） |
| `task_control` | 3 | 384 | 100ms | 本地规则 + 执行器状态机（告警要立即响应） |
| `task_sensor` | 2 | 384 | 200ms | 采集传感器并发布快照 |
| `task_health` | 1 | 256 | 500ms | 心跳汇总 + 决定是否喂狗 |

**任务划分原则**：按**阻塞点**划分，不按功能划分。同一时刻只有一个任务在跑，周期相同又都会阻塞的应该合并。

---

## IPC 对象

| 对象 | 方向 | 满了怎么办 |
|---|---|---|
| `g_q_snapshot` | SensorTask → ControlTask | **丢最旧的**（控制只关心最新状态） |
| `g_q_command` | → ModbusTask | **返回失败，调用方记日志**（★ 命令绝不能静默丢） |
| `g_q_event` | 任何任务 → HealthTask | 丢最旧的 |
| `g_regmap_mutex` | 保护 `reg_map` | — |
| `g_rs485_mutex` | 保护 RS485 收发 | — |

**为什么必须加互斥量**：裸机是单线程，`reg_map` 不需要保护。多任务后 ModbusTask 会写、SensorTask 会写、ControlTask 会读同一个寄存器数组 → 必须加锁。

```c
REGMAP_LOCK();
reg_map_commit_sensors(...);
REGMAP_UNLOCK();
```

⚠️ **临界区里不能有阻塞调用**（`vTaskDelay`、等队列），否则死锁。

---

## 中断优先级的硬性规则

**凡是调用 `xxxFromISR()` 的中断，抢占优先级数值必须 ≥ `configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY`（本项目是 5）。**

注意 FreeRTOS 里**数值越大优先级越低**。违反这条会破坏内核数据结构，表现是**随机死机**。

本项目的中断分配：

| 中断 | 抢占优先级 | 说明 |
|---|---:|---|
| USART3（RS485） | 3 | ⚠️ **不调 FromISR API**，只写环形缓冲，所以可以设高 |
| USART2 | 2 | 同上 |
| USART1（调试） | 3 | 同上 |
| FreeRTOS 内核 | 15 | `configKERNEL_INTERRUPT_PRIORITY` |

**如果以后要在串口 ISR 里唤醒任务**（用 `vTaskNotifyGiveFromISR`），必须把该中断优先级改成 ≥ 5，否则会随机死机。

---

## `FreeRTOSConfig.h` 必须改的两处

文件位置：`third_party/FreeRTOS/include/FreeRTOSConfig.h`（**这个文件是给项目用的，可以改**）

```c
/* 二阶段必须打开这两个 */
#define configCHECK_FOR_STACK_OVERFLOW   2    /* 原来是 0 */
#define configUSE_MALLOC_FAILED_HOOK     1    /* 原来是 0 */
```

| 配置 | 原值 | 为什么必须改 |
|---|---|---|
| `configCHECK_FOR_STACK_OVERFLOW` | 0 | **栈溢出是 RTOS 头号杀手**。不开检查，症状是"随机死机、数据被莫名改写"，几乎无法定位 |
| `configUSE_MALLOC_FAILED_HOOK` | 0 | 堆不够时能立刻知道，否则表现是"任务创建失败但不知道为什么" |

**钩子实现在 `freertos_hooks.c`**：栈溢出时打印任务名 + 快闪灯，方便现场判断。

---

## 从裸机切到 RTOS 的步骤

```text
1. 复制一份 Keil 工程：baremetal.uvprojx → freertos.uvprojx
2. 在 freertos.uvprojx 里：
   - 加回 RTOS_KERNEL 组的 7 个 .c（croutine/event_groups/list/queue/tasks/timers/stream_buffer）
   - 加回 RTOS_PORT 组的 heap_4.c 和 port.c
   - 新建 APP_ENTRY_RTOS 组，加本目录的 5 个 .c
   - 从 APP_ENTRY 组【移除】baremetal 的 main.c 和 stm32f4xx_it.c
   - 从 APP 组【移除】scheduler.c
   - IncludePath 加回两条 FreeRTOS 路径
3. 改 FreeRTOSConfig.h 的两个开关
4. 编译下载
```

⚠️ **两版并存比"同一工程切换"好** —— 出问题时能切回裸机版对比，判断是 RTOS 用法问题还是业务逻辑问题。

---

## 调试技巧

**看栈用了多少**（跑一段时间后调）：

```c
UBaseType_t hw = uxTaskGetStackHighWaterMark(NULL);   /* 本任务 */
printf("剩余栈空间（字）：%u\r\n", (unsigned)hw);
```

**看堆剩余**：

```c
printf("堆剩余：%u 字节\r\n", (unsigned)xPortGetFreeHeapSize());
```

**判断哪个任务在跑**（调试器里看 `pxCurrentTCB->pcTaskName`）。

---

## 常见问题

| 现象 | 原因 |
|---|---|
| 随机死机 | 中断优先级违反规则（见上）、栈溢出 |
| 任务创建失败 | `configTOTAL_HEAP_SIZE` 太小（当前 75KB，够用） |
| 串口丢字节 | 串口中断优先级低于内核允许范围，或被 ModbusTask 长时间占用 |
| `multiply defined symbol SVC_Handler` | 自己在 `stm32f4xx_it.c` 里写了 SVC/PendSV/SysTick，应该交给 `port.c` |
| 蜂鸣器在告警时被云端命令关掉 | 没调 `actuator_manager_set_alarm_lock(1)` |