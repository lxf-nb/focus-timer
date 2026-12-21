# 证据目录（evidence）

> 这里放**板端实测的原始证据**：串口日志与界面截图。
> 手册 §4.3 / §7.1 要求「资料中的"支持"或主机运行结果不能替代板端证据」——所以每一条 L4/L5 用例都要能在这里指到一个文件。

## 命名规范

```
L<n>-<用例编号>-<短描述>.<扩展名>
P<n>-<短描述>.<扩展名>
```

现有文件示例：

| 文件 | 对应用例 | 内容 |
| --- | --- | --- |
| `L4-T19-meminfo.log` | T-19 | `rt_memory_info` 前后输出 |
| `L4-store-selftest.log` | T-10 ~ T-14 | 双扇区存储自检完整串口输出 |
| `P1-rtc-powercut.log` | P1 | 拔电前 / 拔电时长 / 插回后三次读数 |
| `P2-preflight-flash.log` | P2 | `preflight_flash` 完整串口输出 |
| `P3-chime-during-ui.log` | P3 | 正常播 / 播时点屏幕 / 拔喇叭三种输出 |
| `focus-ready.png` | 界面 | READY 主界面实机截图 |

## 每个文件里至少要有

- 日期
- 板子序列号
- 烧录固件提交（`git rev-parse --short HEAD`）
- 该条用例的**原始输出**（不要只写「通过」两字）

## 提交方式

证据文件与代码一起进 Git：`git add docs/evidence && git commit`。
截图用 `.png` 直接提交；串口日志用 `.log` / `.txt` 原文提交，不做删改。
