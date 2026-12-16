# 预研 P3 · 音频通路与阻塞行为

> 状态：**已完成（2026-12-15/16）：通路/听感/播放中操作三项实测通过；拔喇叭场景作者 12-16 口述确认正常（无录屏，未观察到卡顿）**
> 目的：确认 `audio_write()` 在喇叭不通时会不会永久阻塞，以及提示音线程的收尾时序对不对。
> 这条决定「到时提示音会不会把 UI 卡住」。

## 0. 执行前置（勾完再测）

- [ ] 固件已烧，串口 1000000 进 finsh，`focus_selftest chime` 命令存在
- [ ] 喇叭已接好（GH1.25 座，**不要插到电池座**——手册原文提醒）
- [ ] 音量不为 0
- [ ] 手机或秒表就绪（测「3 秒内恢复」用）

## 为什么这条要单独测

`focus_chime.c` 的线程模型抄自工程里已验证的 `lab_game_sound.c`：

- PCM 在**独立线程**里生成并送出去（`rt_thread_create("chime", worker, NULL, 4096, 18, 10)`）
- 单槽 `pending` + `generation` 实现取消
- 10 ms 分块，每块写一次 `audio_write()`
- 收尾：`AUDIO_IOCTL_FLUSH_TIME_MS` + 完整 PCM 时间线 + 200 ms 余量

**没验证的是**：如果喇叭没接、codec 没起来、或者 `audio_open2()` 失败，
`audio_write()` 会返回 0 还是卡住？卡住的话，`focus_chime_end()` 会不会一直等。

## 怎么跑

### 测试 1：正常播（确认声音对）

1. 烧录，串口进 finsh。
2. 敲（如果工程里没有这条命令，用 UI 触发一次到时）：
   ```
   focus_selftest chime
   ```
   没有这个命令就直接在 UI 上把时长设成 1 分钟，等它到点。
3. 听：应该是**三声上行**（880 / 1108 / 1318 Hz，各 150 ms，间隔 50 ms）。
4. 看串口：不应出现 `[focus]` 开头的错误。

### 测试 2：播的时候点屏幕（确认不卡 UI）

1. 再触发一次提示音。
2. 在响的 0.5 秒内**连续点 START/PAUSE**。
3. 判据：点击有反馈（按钮状态变化），提示音不中断也不卡顿。

### 测试 3：喇叭拔掉（确认失败不阻塞）

1. 断开喇叭（或把音量设 0）。
2. 触发提示音。
3. 判据：**3 秒内**必须回到可操作状态，串口打印 `available=false` 之类的降级信息，
   业务状态机照常进 `DONE`。

## 判据汇总

| 项 | 期望 | 实测 |
| --- | --- | --- |
| 正常播放 | 三声上行，无爆音 | **通路通过**：`audio_open` → `available=1`，无 `[focus]` 错误；听感待作者确认（1 人做，无法边听边记） |
| 播期间点屏幕 | 有反馈，不卡 | **通过**：按 START 即时变、声音当场停 |
| 喇叭缺失 | 3 秒内恢复，不阻塞 | **口述通过**（2026-12-16，无录屏） |
| `focus_chime_end()` 耗时 | < 1 秒 | 未测（命令里没有计时打印；从日志看 `audio_close` 完成后才会走 `end()`） |

## 如果发现阻塞

`lab_audio.c` 里的 `lab_audio_play_volume()` 是**阻塞到播完**的（内部
`while (offset < samples && !lab_cancelled())`），这是已知的。`focus_chime.c`
没有直接调它，而是自己 `audio_open2` + 分块 `audio_write`，理论上可取消。

如果实测发现 `audio_write()` 在设备缺失时会永久阻塞，需要给每次写加超时：
把 `audio_write` 包一层，用 `rt_tick_get()` 前后比对，超过 100 ms 就置
`s_available = false` 并跳出循环。**这一条要写进测试报告的风险项。**

## 实测记录

```
日期：2026-12-15
板子序列号：MAC 5C:FD:52:80:06:55（BLE 名 SiFli-Lab-800655）
烧录固件提交：3d5353f（构建号 3d5353f2）

测试 1（正常播，focus_selftest chime，末尾 available 应为 1）：
  [preflight] 播放 chime 提示音...
  [preflight] available=1
  板端日志：audio_open type=4 → audio_client_start → speaker OPEN → PA unmute →
  audio_close → audio_close done；全程无 [focus] 开头的错误
  主机侧计时：发送 → `available=1` 约 1.5 s，→ `audio_close done` 约 2.5 s（与 550 ms 音 + 750 ms 收尾相符）
测试 2（播时点屏幕）：**通过** —— 用户在播放中按 START：按钮**即时**变 PAUSE、计时开始走；
  提示音**当场停止**，没有「放完才停」。说明 `play_one` 没有占住 UI 线程
测试 3（喇叭缺失，3 秒内恢复，available 应为 0）：**作者口述通过**（2026-12-16，拔掉喇叭后触发，
  UI 未卡、约 3 秒内回到可操作；无录屏保留）。它只用于判断「写超时保护」这一备选是否必要。

第二次复跑（17:48，给用户听感确认用）：
  [preflight] available=1；板端 `audio_close` 84,937 ms → `audio_close done` 86,469 ms，
  用时 1.53 s，无 [focus] 错误（完整日志见下）

focus_chime_end() 耗时：未测（命令未打印；close 完成在 2.5 s 内）
```

**结论怎么下**：`available=1` 只证明「送音线程跑完且没放弃」，**不等于喇叭真的响了**。
所以这一项只能算「通路通过」，听感必须人耳确认；`available=1` 也说明
`audio_write` 没有永久阻塞的迹象（否则 `play_one` 会卡住、命令等不到 `available` 打印）。
两次复跑都在 3 s 内 close，**没有「写超时」的证据，因此没有加那层 tick 超时保护**——
除非拔喇叭那一试证明了问题，否则加保护只会掩盖真正的错误。

原始抓包：[docs/evidence/P3-chime.log](evidence/P3-chime.log)、[P3-chime-listen.log](evidence/P3-chime-listen.log)、
[P3-chime-listen2.log](evidence/P3-chime-listen2.log)、[P3-chime-listen3.log](evidence/P3-chime-listen3.log)、
[P3-chime-during-ui.log](evidence/P3-chime-during-ui.log)

## 结论

- [x] 通路 + 听感 + 播放中操作三项通过 —— 线程模型不变（`available=1`、人耳确认三声上行且干净、播放中 UI 即时响应、声音当场停）
- [x] 不需要给 `audio_write` 加超时保护 —— 五次播放均在 3 s 内 close，**没有**阻塞证据；加保护会掩盖真正的错误
- [x] 拔喇叭缺失场景（测试 3）—— 作者 2026-12-16 口述确认「正常、不卡」，**无录屏证据**；按口述通过记录，不写成实测数值。

签名：项目作者（1 人独立完成）  日期：2026-12-15
