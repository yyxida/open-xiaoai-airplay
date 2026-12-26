# OH2P AirPlay 2 v1.0.0

本版适用于小米智能音箱 Pro（OH2P，ARMhf，GLIBC 2.25）。v1.0.0 是本项目的首个正式发布版本，沿用 2026-12-19（JST）归档的 r03 正式包。Shairport Sync 的版本为 5.6.1（`b991d913`），NQPTP 为 1.2.9。AirPlay 2 广播型号保持为 HomePod `AudioAccessory6,1`。

## 下载与安装

从 [GitHub Release](https://github.com/yyxida/open-xiaoai-airplay/releases/tag/v1.0.0) 下载 `OH2P-AirPlay2-v1.0.0-armhf.tar.gz` 和同名 `.sha256` 文件。以下命令在电脑上执行，macOS 可将 `sha256sum` 换成 `shasum -a 256`。

```sh
sha256sum -c OH2P-AirPlay2-v1.0.0-armhf.tar.gz.sha256
tar -xzf OH2P-AirPlay2-v1.0.0-armhf.tar.gz
cd OH2P-AirPlay2-v1.0.0
sha256sum -c SHA256SUMS
```

1. 校验通过后，备份音箱上的 `/data/airplay/` 和已有的 `/data/init.sh`。升级时先停止旧版守护脚本及其子进程。
2. 将 `shairport-sync`、`nqptp`、`voice-watch`、`airplay.sh`、`airplay.conf`、`shairport-sync.conf`、`ready.wav` 七个文件复制到音箱的 `/data/airplay/`。如有自定义名称或提示音，请合并到新版配置或替换音频文件。
3. 在音箱上执行以下命令。听到提示音后，在发送端的隔空播放列表中选择“小爱音箱”。

```sh
cd /data/airplay || exit 1
chmod 755 shairport-sync nqptp voice-watch airplay.sh
./airplay.sh > /dev/null 2>&1 &
```

包内的 `init.sh` 仅供参考。需要开机自启时，在现有 `/data/init.sh` 的前台阻塞命令之前加入下面这一行。已有同一启动项时无需重复添加，请勿覆盖整个文件。

```sh
[ -x /data/airplay/airplay.sh ] && /data/airplay/airplay.sh > /dev/null 2>&1 &
```

## 默认配置

在 `/data/airplay/airplay.conf` 中修改以下变量，完整重启 AirPlay 守护脚本后生效。启动时显式传入的环境变量优先。

| 变量 | 默认值 | 作用 |
| --- | --- | --- |
| `AIRPLAY_VOICE_DUCK` | `1` | 小爱唤醒时压低 AirPlay 音乐，原厂播放器结束播报后平滑恢复。设为 0 关闭 |
| `AIRPLAY_MUSIC_LED` | `1` | 随播放启停音乐灯条，对话结束时按播放状态恢复。设为 0 关闭 |
| `AIRPLAY_DUCK_GAIN` | `20` | 语音期间保留的音乐振幅百分比，范围 0～100 |
| `READY_SOUND_VOLUME` | `40` | 启动提示音期间系统音量控件的上限百分比，范围 0～100，留空关闭限制 |

## 验收与回滚

OH2P 固件 1.62.41 上已实测 r03（dev.3）的提示音限音量、音乐灯条、语音压低和播报后恢复，连续提问和多次打断均能恢复。三个程序与实测版的 SHA-256 一致。正式包将开关和默认值集中到 `airplay.conf`，已通过配置测试及安装文件校验。使用默认配置重新部署后的开机自启和灯效仍待实机复测。

回滚时停止新版守护脚本及子进程，恢复备份的安装目录和启动项，再启动原版。首次安装时只移除本次新增的文件和启动项。

[项目源码及编译说明](https://github.com/yyxida/open-xiaoai-airplay/tree/v1.0.0) · [第三方组件与许可证](https://github.com/yyxida/open-xiaoai-airplay/blob/v1.0.0/THIRD_PARTY_LICENSES.md)
