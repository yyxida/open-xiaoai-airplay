# 小爱音箱 AirPlay 音乐灯条与唤醒降音量源码分析

源码来自 [hitushen/xiaoai-airplay](https://github.com/hitushen/xiaoai-airplay) 默认分支 `master` 的 [d9bac32](https://github.com/hitushen/xiaoai-airplay/commit/d9bac32bb8ccf1452e9c88e37c4182805983c39b)。[参考源码](https://github.com/hitushen/xiaoai-airplay/tree/d9bac32bb8ccf1452e9c88e37c4182805983c39b)固定到该提交。本文基于该提交、作者的 OH2P 部署记录和当前工作区的 ALSA 配置说明，未在音箱上实测。

## 保留音乐灯条

### 音频走固件的可视化链路

AirPlay 1 的 RTP 和 AirPlay 2 的实时、缓冲音频最终都交给同一个 `AplayHandler`。它启动 `aplay -q -D <device> -t raw -f S16_LE -c <声道数> -r <采样率>`，把解码后的浮点采样转换成 16 位小端 PCM，再写入子进程的 stdin。设备名直接来自配置。[AP1 RTP](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/vendor/shairplay/src/raop/rtp.rs#L237) · [AP2 实时](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/vendor/shairplay/src/raop/realtime_audio.rs#L111) · [AP2 缓冲](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/vendor/shairplay/src/raop/buffered_audio.rs#L347) · [PCM 写入与 aplay 参数](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L581)

作者记录的有效部署用的是 `device: default`。在文档记录的 OH2P 配置上，ALSA `default` 经过 `plug → vis (FIFO) → copy → softvol (mysoftvol) → dmixer`。原生 `vis/ledd` 使用这条音频链路产生音乐灯条效果，`dmixer` 让 AirPlay 和小爱自身的声音可以混音。灯条怎样随声音变化由音箱固件负责。[OH2P 部署记录](https://blog.hitushen.cn/archives/xiaai-agent-airplay-from-flash) · [本仓库 ALSA 链路记录](airplay.md#L14)

**当前快照存在配置差异。** 上游 README 写的是 `aplay -D default`，Rust 内建默认值和示例 YAML 却都是 `Playback`。启动脚本读取 `/data/open-xiaoai/airplay.yaml`，缺少配置文件或省略 `device` 时会使用内建值。复现作者记录的灯效路径需要显式设置 `device: default`，并确认目标固件的 `/etc/asound.conf` 中该设备经过 `vis`。实际 `Playback` 指向的链路取决于设备上的 ALSA 配置。[上游 README](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/README.md#L8) · [Rust 默认值](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L48) · [配置读取](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L154) · [示例 YAML](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/airplay.example.yaml#L6) · [启动脚本](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/start-airplay.sh#L3)

### 播放和语音事件控制音乐灯开关

| 时机 | 源码行为 |
| --- | --- |
| 第一个 AirPlay 音频会话初始化 | 活跃会话数从 0 变成 1 时，调用 `/bin/show_led 14`，随后启动 `aplay`。 |
| 最后一个音频会话销毁 | 关闭该会话的 `aplay`，活跃会话数归零时调用 `/bin/shut_led 14`。 |
| 语音结束或压低超时 | 若灯控开启且仍有活跃音频会话，再调用一次 `/bin/show_led 14`，切回音乐灯。 |

灯控默认启用，灯编号为 14，命令通过 `/bin/sh -c` 异步启动，并设置 `LED_PARENT=xiaoai-airplay`。开灯依据会话状态，早于首帧输出。命令结果和输出被丢弃，因此程序记录补点灯也只能证明发起了调用，真机灯态仍需观察。显式开关负责选中音乐灯，随音乐变化的部分依赖上面的原生音频链路。[灯控命令](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L122) · [会话初始化](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L529) · [会话销毁](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L621) · [语音结束后的补点灯](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L437)

## 唤醒小爱时自动降低 AirPlay 音量

### 从日志识别语音活动

`main()` 启动后台任务 `watch_voice()`，默认每 200 ms 轮询 `/tmp/mico_aivs_lab/event.log`、`/tmp/mico_aivs_lab/instruction.log` 和 `/tmp/open-xiaoai/monitor.log`。每个文件第一次读到时记录文件末尾，后续只读追加内容。默认模式匹配如下。[任务启动](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L511) · [文件读取与匹配](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L342) · [示例配置](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/airplay.example.yaml#L15)

| 事件 | 默认匹配内容 | 动作 |
| --- | --- | --- |
| 开始 | `"namespace":"SpeechWakeup"`、`"name":"DuplexRecognizeStarted"` 或 `唤醒词` | 设置压低状态，刷新开始时间并清除之前的恢复计时。 |
| 结束 | `"name":"Finish","namespace":"Dialog"` 或 `"name":"ExitContinuousDialog"` | 从观察到结束事件起，默认延迟 1.5 秒恢复，给回应留出时间。 |
| 超时 | 距最近一次开始事件满 60 秒 | 即使没有收到结束事件，也恢复播放增益。 |

匹配用的是逐行子串，所以日志格式变化会影响命中，尤其是 `Dialog.Finish` 的字段顺序和空白。轮询将一批日志归并为“看到开始”和“看到结束”两个标志。同一批若两者都出现，会先设置压低，再开始计算恢复延迟。日志轮转只在新文件长度小于旧偏移量时重置位置。[默认事件与时序](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L84) · [状态更新](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L405)

### 在写入 ALSA 前缩放 AirPlay PCM

`PlaybackState` 分别保存发送端音量增益、语音压低系数和当前压低状态。收到发送端的 dB 音量后，程序用 `10^(min(dB, 0) / 20)` 转成振幅增益，`≤ −144 dB` 映射为静音。每个 PCM 缓冲写入前读取一次有效增益，逐采样相乘、限幅，再转换成 `S16_LE`。正常播放使用发送端增益，语音期间使用“发送端增益 × 0.2”。默认系数相当于额外衰减约 14 dB，恢复时继续使用发送端此时的音量。增益按缓冲切换，没有渐变，实际听到变化还受日志轮询和已排队的音频影响。[发送端音量回调](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/vendor/shairplay/src/raop/handlers_ap1.rs#L431) · [有效增益](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L289) · [PCM 缩放](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L595) · [dB 换算](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L685)

压低发生在 AirPlay 自己的输出缓冲区，小爱原生 TTS 继续使用固件原有的音量。新会话默认把发送端增益重置为 1.0，以清除上一个设备留下的衰减。语音压低标志独立保存，所以在对话期间切换投放设备，新音频仍会应用语音系数。[共享播放状态](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L279) · [新会话音量重置](https://github.com/hitushen/xiaoai-airplay/blob/d9bac32bb8ccf1452e9c88e37c4182805983c39b/src/main.rs#L529)

## 对当前项目的参考

当前工作区的 AirPlay 1 和 AirPlay 2 都已将 Shairport Sync 的 `output_device` 设为 `default`，具备复用原生可视化链路的配置。上游新增的可借鉴机制是**按会话启停音乐灯、语音结束后补点灯**，以及**将日志驱动的临时衰减乘入 AirPlay 自己的 PCM 增益**。当前工作区使用 Shairport Sync，对应实现点应是它的播放生命周期和软件音量路径。真机验收时需分别观察灯条是否随音乐变化、唤醒时音乐是否压低、小爱回应是否保持原音量，以及对话结束后音乐和灯条是否恢复。[AirPlay 1 配置](../airplay1/shairport-sync.conf#L25) · [AirPlay 2 配置](../airplay2/shairport-sync.conf#L26)

本项目的独立临时衰减层、控制接口和验收方案见 [Shairport Sync 语音闪避设计](voice-duck-design.md)。
