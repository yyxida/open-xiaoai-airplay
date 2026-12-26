# open-xiaoai-airplay

让刷机后的小爱音箱 Pro 支持 **AirPlay 2**，iPhone / iPad / Mac 可以直接在“隔空播放”里选择音箱投送音频。

- AirPlay 音频走局域网；小爱语音功能继续使用原厂服务
- 不修改固件、不重启任何小米系统服务
- 与小爱自身的声音混音输出：播放中喊“小爱同学”可以正常唤醒对话
- AirPlay 音量只在软件内调节，不改动小爱自身的音量
- 开机自动启动，就绪后播放提示音（默认系统音量上限 40%）
- 音乐灯条随 AirPlay 开启、停止；小爱回应结束后恢复灯条
- 小爱唤醒时自动降低 AirPlay 音乐，默认保留 20% 振幅，实际 TTS 播报结束后平滑恢复

基于 [Shairport Sync](https://github.com/mikebrady/shairport-sync) + [NQPTP](https://github.com/mikebrady/nqptp) 交叉编译，运行在 [open-xiaoai](https://github.com/idootop/open-xiaoai) 刷机后的音箱上。

## 正式版 v1.0.0

**[下载 OH2P AirPlay 2 安装包](https://github.com/yyxida/open-xiaoai-airplay/releases/download/v1.0.0/OH2P-AirPlay2-v1.0.0-armhf.tar.gz)** · [发布页与校验文件](https://github.com/yyxida/open-xiaoai-airplay/releases/tag/v1.0.0) · [安装与验收记录](docs/release-r03.md)

v1.0.0 沿用 r03 实机验收的三个程序，保留 HomePod 广播型号 `AudioAccessory6,1`。GitHub 自动生成的 Source code 压缩包中，`airplay2/` 仍保留原项目的预编译程序。直接安装增强版请使用上面的安装包。

## 已测试环境

> [!IMPORTANT]
> 已在 OH2P 上测试过基础 AirPlay 和增强功能，其他型号 / 固件请先确认系统环境（见[技术细节](docs/airplay.md#设备环境)）。

| 项 | 版本 |
| --- | --- |
| 音箱 | Xiaomi 智能音箱 Pro（**OH2P**） |
| 固件 | **1.58.6**（原项目基础验证）；**1.62.41**（r03 增强功能实机验收），armhf / glibc 2.25 |
| SSH | Dropbear 2017.75 |
| 发送端 | iPhone、iPad、Mac |

| 场景 | AirPlay 2 | AirPlay 1 |
| --- | --- | --- |
| 网易云等音乐 App | ✅ | ✅ |
| B 站等视频 App、系统音频、游戏 | ✅ | ❌ 发送端只发静音 |
| 播放中唤醒“小爱同学” | ✅ | ✅ |
| 重启后自动启动（原项目） | ✅ | ✅ |
| r03 音乐灯、提示音限音量、小爱播报时压低音乐并在结束后恢复 | ✅ | 不包含 |

## 目录结构

```
airplay2/          # AirPlay 2：源码、配置、启动脚本（新二进制由 build/dist 生成）
├── shairport-sync  # 原项目预编译文件
├── nqptp          # 原项目预编译文件
├── shairport-sync.conf
├── airplay.conf   # 语音闪避、灯条和提示音配置
├── airplay.sh     # 守护脚本：等待网络就绪、启动并守护 nqptp / shairport-sync、就绪提示音
├── ready.wav      # 默认的就绪提示音（可替换）
├── voice-watch.c  # 语音事件监听和音乐灯控制源码（编译为 voice-watch）
└── init.sh        # 开机入口 /data/init.sh 中需要的一行
airplay1/          # AirPlay 1（classic）：只支持音乐类 App，备用
build/             # 交叉编译脚本、Dockerfile、补丁
docs/
├── airplay.md     # 技术细节、调试方法、已知问题
└── ssh-pubkey.md  # 小爱音箱启用 SSH 公钥认证
```

## 安装

音箱需已按 open-xiaoai 的[刷机教程](https://github.com/idootop/open-xiaoai/blob/main/docs/flash.md)刷入补丁固件，并可通过 SSH 登录。推荐先配置 [SSH 公钥认证](docs/ssh-pubkey.md)。升级前请备份 `/data/airplay/` 和现有的 `/data/init.sh`，停止旧版守护脚本及其子进程。

下载并解压 [v1.0.0 安装包](https://github.com/yyxida/open-xiaoai-airplay/releases/tag/v1.0.0)，在解压出的 `OH2P-AirPlay2-v1.0.0/` 目录执行以下命令。请将 IP 换成自己的音箱地址。

```bash
# 音箱上的 Dropbear 只支持 ssh-rsa；scp 需要 -O 使用旧协议
SPEAKER=root@192.168.31.240
O="-o HostKeyAlgorithms=+ssh-rsa -o PubkeyAcceptedAlgorithms=+ssh-rsa"

ssh $O $SPEAKER 'mkdir -p /data/airplay'
scp -O $O shairport-sync nqptp voice-watch shairport-sync.conf airplay.conf airplay.sh ready.wav $SPEAKER:/data/airplay/
ssh $O $SPEAKER 'chmod +x /data/airplay/shairport-sync /data/airplay/nqptp /data/airplay/voice-watch /data/airplay/airplay.sh'

# 立即启动
ssh $O $SPEAKER '/data/airplay/airplay.sh > /dev/null 2>&1 &'
```

开机自启：固件开机时会执行 `/data/init.sh`，在其中**追加**一行（不要覆盖已有内容）：

```sh
[ -x /data/airplay/airplay.sh ] && /data/airplay/airplay.sh > /dev/null 2>&1 &
```

> [!NOTE]
> 如果 `/data/init.sh` 里原来是 open-xiaoai client 的启动脚本，它会先等待外网可用，再在前台运行 client，追加在末尾的命令永远执行不到。
> 请把这一行放到 client 启动命令之前；如果已经不再使用 open-xiaoai server，可以直接停用 client（详见[技术细节](docs/airplay.md#open-xiaoai-client)）。

启动后约十几秒听到提示音，即可在 iPhone / iPad / Mac 的“隔空播放”中选择“小爱音箱”。

### 常用配置

`/data/airplay/shairport-sync.conf`：

- `name`：隔空播放列表中显示的名字
- `default_airplay_volume`：启动后首次连接的音量（-30 ~ 0，默认 -24 即 20%；运行期间会记住上次的音量）

`/data/airplay/airplay.conf`：

- `AIRPLAY_VOICE_DUCK=1`：默认启用小爱唤醒自动降音量。
- `AIRPLAY_MUSIC_LED=1`：默认启用音乐灯条，并在语音结束后按播放状态恢复。
- `AIRPLAY_DUCK_GAIN=20`：语音期间保留 20% 的原有音乐振幅（约 -14 dB）。
- `READY_SOUND_VOLUME=40`：提示音期间系统 `mysoftvol` 控件上限为 40%；原音量更低则保持，播完恢复原值。空值关闭限制。

编辑配置文件顶部的默认数值后，完整重启 AirPlay 守护脚本即可生效，环境变量可以临时覆盖默认值。

`/data/airplay/airplay.sh`：

- `READY_SOUND`：就绪提示音，默认是 `/data/airplay/ready.wav`，**可替换**：直接用自己的 wav / mp3 / opus 覆盖 `ready.wav`，
  或把 `READY_SOUND` 指向其他文件（包括系统自带的音效，见[技术细节](docs/airplay.md#就绪提示音)）；置空则不播放。`ready.wav` 不存在时使用系统自带的 `bluetooth_connect.opus`。

仅修改 `shairport-sync.conf` 时可重启 Shairport Sync 子进程，由守护脚本重新拉起；修改 `airplay.conf` 则需要完整重启守护。

## 从源码编译

需要 Docker（macOS 上用 OrbStack / Docker Desktop，amd64 镜像经 Rosetta 运行）：

```bash
git clone https://github.com/mikebrady/shairport-sync.git   # 与本仓库放在同级目录
git -C shairport-sync checkout b991d913
cd open-xiaoai-airplay/build
./build.sh              # AirPlay 2，产物在 build/dist/
# AIRPLAY=1 ./build.sh  # 仅在需要 AirPlay 1 时单独运行，会覆盖同名输出
```

自行编译 AirPlay 2 时，取 `build/dist/` 下的 `shairport-sync`、`nqptp`、`voice-watch` 和 `airplay2/` 下的 `airplay.sh`、`airplay.conf`、`shairport-sync.conf`、`ready.wav`，放在同一个目录后按[安装步骤](#安装)部署。详见[语音闪避设计与验收](docs/voice-duck-design.md)。

编译基于 open-xiaoai 提供的交叉编译环境 [`idootop/open-xiaoai-runtime:oh2p`](https://github.com/idootop/open-xiaoai/tree/main/packages/runtime)，详见[技术细节](docs/airplay.md#编译)。增强版采用固定上游版本：Shairport Sync 5.6.1（`b991d913`）、NQPTP 1.2.9。AP2 构建会应用 HomePod 型号补丁（AudioAccessory6,1）。

## 致谢

- [open-xiaoai](https://github.com/idootop/open-xiaoai)：小爱音箱刷机补丁、SSH 访问和交叉编译环境，本项目的一切都建立在它之上
- [Shairport Sync](https://github.com/mikebrady/shairport-sync)：AirPlay / AirPlay 2 音频接收端
- [NQPTP](https://github.com/mikebrady/nqptp)：AirPlay 2 所需的 PTP 时钟同步
- 以及 FFmpeg、OpenSSL、mbed TLS、libsodium、libgcrypt、libplist、popt、libconfig 等开源项目

## 许可证

本仓库自己编写的脚本、补丁和文档使用 [MIT](LICENSE) 许可证。

预编译二进制包含多个第三方组件，各自遵循其原有许可证（其中 NQPTP 为 GPL-2.0，FFmpeg、libgcrypt 等为 LGPL），
完整列表、上游源码版本及获取方式见 [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md)。

本项目与 Apple、小米无关。AirPlay 是 Apple Inc. 的商标。
