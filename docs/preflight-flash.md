# 预研 P2 · FS_REGION 可擦写性

> 状态：**已上板实测（2026-12-15），路线 A 成立**；命令仍编在 `main.bin` 里，可复跑
> 目的：确认 `0x129A0000` 起的 4 MB 空闲分区能否被应用直接擦写。这条决定存储方案走 A 还是 B。

## 0. 执行前置（勾完再测）

- [ ] 固件已烧（`peripheral_lab/tests/build_board.sh`，**完整下载配置**，分区表一起下）
- [ ] 串口 1000000 进 finsh，敲 `help` 能看到 `preflight_flash`
- [ ] 已知风险：若分区表与预期不符，第 1 步就返回 `FAIL: 0x129A0000 不在 NOR flash 映射内`，先查分区表再加代码

**期望的关键输出（逐字对照）**：
```
[preflight] OK: 句柄 0x...
[preflight] 擦除返回 0（RT_EOK=0），耗时 __ ms
[preflight] 写入返回 20（期望 20），耗时 __ ms
[preflight] 读回 20 B: 46 4F 43 55 53 50 32 00 01 12 9A 00 00 DE AD BE EF 5A A5 3C
[preflight] OK: 读回一致
[preflight] ===== 结论：路线 A 成立，可直接用 rt_flash_* =====
```

## 怎么跑

1. 编译并烧录（用 SDK/CodeKit 的完整下载配置，不要单写 bin）：
   ```bash
   cd peripheral_lab/tests
   ./build_board.sh
   ```
2. 串口连板子，波特率 1000000（finsh 控制台），敲：
   ```
   preflight_flash
   ```
3. 把完整输出贴到下面「实测记录」。

只想知道擦除耗时（不改数据）：
```
preflight_flash 1
```

## 命令做了什么

| 步 | 动作 | 失败含义 |
| --- | --- | --- |
| 1 | `rt_flash_get_handle_by_addr(0x129A0000)` | 地址不在 NOR 映射内 → 分区表与预期不符 |
| 2 | 读 16 B 原始内容 | 读失败 → 驱动没起来 |
| 3 | 擦 4 KB（`SPI_NOR_SECT_SIZE`） | 返回非 `RT_EOK` → 被写保护 |
| 4 | 写 20 B 特征串 | 返回值 ≠ 20 → 写被拒或被截断 |
| 5 | 读回 `memcmp` | 不一致 → 写保护或地址算错 |
| 6 | 再擦一次还原 0xFF | 不污染后续业务数据 |

## 判据

- **读回一致** → 路线 A 成立。`focus_store_flash.c` 不用改，直接进 W3 上板联调。
- **写返回 0 / 擦非 RT_EOK** → 先试 `rt_flash_remove_protect(addr)` 或
  `rt_flash_disable_protect(addr)`（`drv_flash.h:117/124/131`），再跑一次。
- **仍然失败** → 改走路线 B：在工程内自维护 `custom_mem_map.h` 加一个 FAL 分区。
  这是方案 §4.1 的备选，代价是多一层 FlashDB 依赖与调试面。

## 顺带要记的两个数

这两个数直接进测试报告，也是「擦除期间中断被关多久」的实测依据：

| 项 | 实测值 | 说明 |
| --- | --- | --- |
| 单次 4 KB 擦除耗时 | **1 ms** | 命令会打印；这是中断被关的最长时间 |
| 单次 20 B 写入耗时 | **1 ms** | 命令会打印；这是每次落盘的阻塞时长 |

> 实测两者都是 1 ms，比预想的 30–50 ms 快得多（该 NOR 的 4 KB 扇区擦除本身很快）。
> 结论：即便落盘在工作线程，也不会造成可感卡顿；「每条记录一次擦除」的代价主要在
> 寿命（见 §4.1 的 8.5 年算术），不在延迟。

## 实测记录

```
[preflight] ===== P2: FS_REGION 可擦写性 =====
[preflight] 分区基址 0x129A0000，大小 0x00400000
[preflight] 测试扇区 0x129A0000（4 KB）
[preflight] OK: 句柄 0x20031968
[preflight] 擦前 16 B: FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF
[preflight] 擦除返回 0（RT_EOK=0），耗时 1 ms
[preflight] 擦后 16 B: FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF
[preflight] 写入返回 20（期望 20），耗时 1 ms
[preflight] 读回 20 B: 46 4F 43 55 53 50 32 00 01 12 9A 00 00 DE AD BE EF 5A A5 3C
[preflight] OK: 读回一致
[preflight] 还原擦除返回 0
[preflight] ===== 结论：路线 A 成立，可直接用 rt_flash_* =====

日期：2026-12-15
板子序列号：MAC 5C:FD:52:80:06:55（BLE 名 SiFli-Lab-800655）
烧录固件提交：3d5353f（构建号 3d5353f2）

单次 4 KB 擦除耗时：1 ms
单次 20 B 写入耗时：1 ms
```

原始抓包：[docs/evidence/P2-preflight-flash.log](evidence/P2-preflight-flash.log)

## 结论

- [x] 路线 A 成立，存储方案不变
- [ ] 需要先解除写保护
- [ ] 改走路线 B

签名：项目作者（1 人独立完成）  日期：2026-12-15
