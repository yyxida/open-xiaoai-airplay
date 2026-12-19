# Shairport Sync 临时音量衰减层设计

状态：dev.3 已由用户实机验收。提示音、音乐灯条、唤醒自动降音量、回答期间打断和再次提问均可正常恢复。基线为 Shairport Sync 5.6.1 (`b991d913`)、[hitushen 源码分析](hitushen-xiaoai-airplay-analysis.md) 及 Ubuntu 上保留 HomePod 修改的源码。

## 1. 目标及音频边界

小爱唤醒或连续对话期间临时降低 AirPlay 音乐，结束后恢复到发送端当前音量。原厂语音、提示音及系统 `mysoftvol` 音量保持其原有行为。首期针对当前 AirPlay 2 的 48 kHz、S16_LE、`vernier` 配置，兼顾公用代码中的其他输出格式和插值分支。

```mermaid
flowchart LR
    A[AirPlay 解码及缓冲] --> B[原有 DSP 与插值]
    B --> C[原有软件音量与临时衰减]
    C --> D[抖动及输出格式转换]
    D --> E[ALSA default]
    E --> F[plug / vis / copy]
    F --> G[mysoftvol]
    G --> H[dmixer]
    I[原厂语音输出] --> H
    H --> J[扬声器]
    K[原厂语音事件日志] --> L[语音监听器]
    L --> M[本地控制接口]
    M --> C
```

音乐灯条获取的是衰减后的 PCM，灯效幅度可能随音乐衰减而变化。提示音的 `READY_SOUND_VOLUME` 是独立功能，当前设计不调用全局 `amixer`，也不要求修改 `/etc/asound.conf`。

## 2. 源码接入点

上游固定版本 `player.c` 已有以下音量处理路径。

| 代码位置 | 现有职责 | 设计处理 |
| --- | --- | --- |
| [`player_volume_without_notification()`](https://github.com/mikebrady/shairport-sync/blob/b991d913/player.c#L5204) | 在音量锁内计算发送端软件/硬件衰减，将软件增益保存于 `conn->fix_volume`（Q16，65536 为 1.0） | 保留发送端基准增益、静音与音量通知语义；另存临时状态 |
| [`process_sample()`](https://github.com/mikebrady/shairport-sync/blob/b991d913/player.c#L1892) | 高精度增益计算、抖动、输出格式转换；Loudness DSP 已应用音量时跳过基准乘法 | 将临时增益合入量化前的计算，普通分支合成 Q16 增益，Loudness 分支仅额外应用临时增益 |
| [`stuff_buffer_basic_32()`](https://github.com/mikebrady/shairport-sync/blob/b991d913/player.c#L3003)、[`stuff_buffer_vernier()`](https://github.com/mikebrady/shairport-sync/blob/b991d913/player.c#L3073)、[`stuff_buffer_soxr_32()`](https://github.com/mikebrady/shairport-sync/blob/b991d913/player.c#L3221) | 同步插值并逐采样调用 `process_sample()` | 在每个输出帧确定一次衰减值，各声道共用该值，覆盖三条路径及无同步分支 |
| [`player_thread_func()`](https://github.com/mikebrady/shairport-sync/blob/b991d913/player.c#L3584) | 音频播放主循环、抖动判定及写入输出后端 | 在每个待处理缓冲获取状态快照，临时衰减或渐变时启用适当抖动；保持帧计数、时间戳与输出调用 |

增益关系为 `effective_gain = airplay_gain × duck_gain`。正常状态 `duck_gain = 1.0`；默认语音状态为 `0.2`（约 -14 dB）。Q16 衰减用足够宽的整数中间值合成，系数限定在 0～1，避免溢出与额外放大。关闭功能或正常增益时走原有计算路径。保持发送端静音优先；原有软件静音分支继续生成静音。

渐变按输出帧数推进（48 kHz 下，100 ms 为 4800 帧），每帧统一用于左右声道，使用实时线程拥有的当前增益，重新触发时从当前值向新目标渐变。接入点位于原有 PCM 量化之前，避免在 16 位输出上二次量化。新增逻辑不得改变帧数、插值、时间戳、缓冲长度或 ALSA 写入频率。音频线程只读取无锁状态快照并计算增益，文件读取、IPC、日志匹配均由非实时线程处理。

## 3. 语音事件及状态控制

独立语音监听器参考 hitushen，先在真实固件上确认 `/tmp/mico_aivs_lab/event.log`、`/tmp/mico_aivs_lab/instruction.log`、`/tmp/open-xiaoai/monitor.log` 中哪些存在、事件语义及语音播放结束时点。读取新追加记录，兼顾日志截断、轮转与不完整行。首次打开从现有文件末尾开始，避免旧记录触发衰减。结构化事件优先按字段匹配，避免依赖 JSON 字段顺序。

| 事件 | 状态转换 |
| --- | --- |
| `SpeechWakeup` / `DuplexRecognizeStarted` | 进入衰减，刷新当前语音期限，取消前一次恢复计时 |
| `SpeechSynthesizer.Speak` / `SpeakStream` | 标记预计有 TTS 播报，继续保持衰减 |
| `Dialog.Finish` / `ExitContinuousDialog` | 仅用于无播报时的恢复及未采到极短 TTS 的兜底 |
| `player_get_context` 的 `is_tts=1` | 确认 TTS 真实播放状态，持续衰减 |
| 确认播报后的两个有效非 TTS 状态 | 平滑恢复，随后按 AirPlay 活跃状态恢复音乐灯 |
| 恢复等待中再次唤醒 | 取消恢复，维持或重新进入衰减 |
| 事件缺失或监听器失效 | 超时自动恢复 |

日志轮询 200 ms、衰减振幅 20%、下降渐变 100 ms、恢复渐变 300 ms，从最近有效开始事件起最长衰减 60 s。语音活动期间每 400 ms 异步查询 `ubus call mediaplayer player_get_context '{}'`，单次查询超时 800 ms，失败时保持未知状态；音频租约仍按原频率刷新。没有 TTS 指令或播报证据时沿用 `Dialog.Finish` 后 1500 ms 的回退；出现 TTS 指令但采样未命中实际播放时，需要至少两个有效非 TTS 结果及最近 TTS 指令后的 5 秒保护时间。再唤醒时清除上轮播报证据并忽略上轮未完成查询的结果，避免旧播报 STOP 触发新对话恢复。

实机日志依据：连续对话和关闭连续对话均观测到 `player_get_context` 返回的内层 `info` JSON 在播报期间含 `status=1,is_tts=1`，结束后 `is_tts` 消失。四段播报结束时 `status=3`（21:22:53、21:23:13、21:23:20、21:23:35）；另一次实测在 21:39:55 返回 `status=0` 并保持空闲。dev.2 漏掉了 `status=0` 导致未恢复，dev.3 将 0～3 均作为可解析状态，并以 `is_tts` 判定是否播报。连续对话事件日志中的 `UNKNOWN/STOP` 在重唤醒时也可能代表旧播报被打断，而关闭连续对话时没有可靠上报该事件，因此统一使用本地播放器上下文。

语音状态独立于播放连接。对话中换设备或重新建立播放会话，新会话读取当前有效的衰减；停止播放不阻止语音期限自然结束。用户在对话中调节 AirPlay 音量时，更新原有基准增益，恢复时取消临时系数。

## 4. 控制接口与故障恢复

实现采用本机短期状态文件 `/tmp/airplay-voice/duck`，内容为单调时钟到期毫秒数和振幅百分比。`voice-watch` 每 200 ms 刷新有效状态，使用原子重命名发布，最大租期 1200 ms；正常状态删除文件。Shairport Sync 的普通优先级控制线程每 50 ms 检查一次，核对文件类型、权限、格式及期限。目录为 0700，文件仅由运行用户写入。监听器重启时从日志末尾开始，已有衰减状态失效后可自动恢复。

控制线程用 32 位无锁原子变量和序列号发布完整的增益与期限快照。音频线程在每个缓冲处理前检查时间与快照，过期或不完整时选择 1.0，即使控制线程停止也能恢复。通过发布版 `airplay.sh` 默认开启，单独运行未配置环境变量的 Shairport Sync 或缺文件、初始化失败时按正常 AirPlay 播放。

音乐灯条由 `voice-watch active/inactive` 钩子与语音状态共同控制，Shairport Sync 活跃状态结束延迟为 3 秒。活动标记在 Shairport Sync 守护重启前后清除，watcher 单独重启时可重新识别在播状态。语音结束且仍在播放时重新执行 `show_led 14`，会话结束时执行 `shut_led 14`，命令使用独立进程并限制执行时间。语音闪避和灯条可独立启用。

## 5. 集成和回滚

现有编译脚本应用 `build/patches/0003-voice-duck.patch`，AirPlay 2 同时编译 `airplay2/voice-watch.c` 生成 `build/dist/voice-watch`。部署时备份原有文件，把新 `shairport-sync`、`voice-watch`、`airplay.conf`、配置与启动脚本一起放入 `/data/airplay`。发布版使用 `/data/airplay/airplay.sh` 默认启用语音闪避、音乐灯、20% 保留振幅及提示音 40% 上限。调整 `airplay.conf` 中的变量并完整重启守护即可生效，关闭对应开关或恢复备份可回滚。

## 6. 验收

- 离线测试：衰减 1.0 时输出与原路径一致；0.2 时验证振幅、各声道比例、静音、S16_LE 量化与渐变边界；覆盖 basic、vernier、适用时 soxr、Loudness 分支及其他启用输出格式。
- 状态测试：乱序、重复、过期日志、轮转、缺结束事件、连续唤醒、监听器重启/退出、控制线程异常、新 AirPlay 会话和用户中途调音量。
- 构建验收：ARMhf、GLIBC ≤ 2.25、动态依赖、版本及 SHA256，功能关闭时保持原有播放路径。
- 实机验收：正常 AirPlay、视频切换与连续播放；唤醒时音乐压低且小爱回应与系统音量不变；对话完成后恢复到发送端最新音量；比较 CPU、XRUN、音画同步、灯效与原厂功能。未取得实机结果前均标记待验证。

本轮已通过 `tests/voice-watch-test.py` 与 `tests/voice-duck-test.py` 的主机模拟测试、BusyBox ash 语法检查、固定版本 AP1/AP2 交叉编译及 AirPlay 2 产物 SHA256 校验。新 AP2 Shairport Sync 的最高 GLIBC 为 2.25，`voice-watch` 为 2.4；两者在 QEMU 使用 OH2P 原厂运行库通过版本/基本启动检查。dev.3 的实际原厂日志命中、音频输出和灯态已由用户验收；正式版的配置默认值与开机自启仍待重新部署验证。公开源码可使用现有编译脚本生成安装产物。
