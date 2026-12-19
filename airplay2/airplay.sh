#!/bin/sh
# 小爱音箱 AirPlay 接收端
#
# 守护运行 nqptp（AirPlay 2 时钟同步）和 shairport-sync，异常退出后自动重启。
# 只依赖局域网，不需要外网。
# 开机自启：将同目录下的 init.sh 放到 /data/init.sh

DIR=/data/airplay
# 可调功能位于 airplay.conf；启动时的环境变量可覆盖配置默认值。
SETTINGS="${AIRPLAY_SETTINGS:-$DIR/airplay.conf}"
# 先保存显式传入的值（包括空值），配置文件只提供默认设置。
unset override_duck override_led override_gain override_ready
[ "${AIRPLAY_VOICE_DUCK+x}" ] && override_duck=$AIRPLAY_VOICE_DUCK
[ "${AIRPLAY_MUSIC_LED+x}" ] && override_led=$AIRPLAY_MUSIC_LED
[ "${AIRPLAY_DUCK_GAIN+x}" ] && override_gain=$AIRPLAY_DUCK_GAIN
[ "${READY_SOUND_VOLUME+x}" ] && override_ready=$READY_SOUND_VOLUME
if [ -r "$SETTINGS" ]; then
    . "$SETTINGS"
fi
export AIRPLAY_VOICE_DUCK="${override_duck-${AIRPLAY_VOICE_DUCK-1}}"
export AIRPLAY_MUSIC_LED="${override_led-${AIRPLAY_MUSIC_LED-1}}"
export AIRPLAY_DUCK_GAIN="${override_gain-${AIRPLAY_DUCK_GAIN-20}}"
READY_SOUND_VOLUME="${override_ready-${READY_SOUND_VOLUME-40}}"

# 调试时可指定其他配置：CONF=/tmp/sps-debug.conf /data/airplay/airplay.sh
CONF="${CONF:-$DIR/shairport-sync.conf}"
# AirPlay 就绪后播放的提示音（本地播放），置空则不播放。
# 默认使用同目录下的 ready.wav，可替换为任意 miplayer 支持的音频（wav / mp3 / opus）；
# ready.wav 不存在时使用系统自带的提示音
READY_SOUND="${READY_SOUND-$DIR/ready.wav}"
if [ -n "$READY_SOUND" ] && [ ! -f "$READY_SOUND" ]; then
    READY_SOUND=/usr/share/sound/bluetooth_connect.opus
fi
PIDFILE=/tmp/airplay.pid

# 避免重复启动多个守护进程
if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
    echo "AirPlay 已在运行（pid $(cat "$PIDFILE")）"
    exit 0
fi
echo $$ > "$PIDFILE"

export AIRPLAY_WATCH_PARENT=$$

if [ "$AIRPLAY_VOICE_DUCK" = 1 ] || [ "$AIRPLAY_MUSIC_LED" = 1 ]; then
    if [ ! -x "$DIR/voice-watch" ]; then
        echo '缺少 voice-watch，关闭语音闪避和音乐灯' >&2
        AIRPLAY_VOICE_DUCK=0
        AIRPLAY_MUSIC_LED=0
    fi
fi

run_forever() { # run_forever <log> <cmd...>
    log=$1
    shift
    while true; do
        "$@" > "$log" 2>&1
        sleep 5
    done
}

# 等待 Wi-Fi 拿到 IP：开机时过早启动 nqptp / shairport-sync，
# nqptp 会一直锁定不了主时钟，投送能连上但没有声音
while ! ip -4 addr show wlan0 2>/dev/null | grep -q inet; do
    sleep 2
done
sleep 3

# 等待系统 mDNS 服务就绪
while ! ps | grep -v grep | grep -q /usr/bin/mdnsd; do
    sleep 2
done

# AirPlay 1 版本没有 nqptp
if [ -x "$DIR/nqptp" ]; then
    run_forever /tmp/nqptp.log "$DIR/nqptp" &
fi

if [ "$AIRPLAY_VOICE_DUCK" = 1 ] || [ "$AIRPLAY_MUSIC_LED" = 1 ]; then
    (
        while kill -0 "$AIRPLAY_WATCH_PARENT" 2>/dev/null; do
            "$DIR/voice-watch" watch > /tmp/airplay-voice.log 2>&1
            sleep 5
        done
    ) &
fi

run_shairport() {
    # 包括 shairport-sync 崩溃在内，清理上一会话的音乐灯状态。
    if [ "$AIRPLAY_MUSIC_LED" = 1 ]; then
        "$DIR/voice-watch" inactive
    fi
    "$DIR/shairport-sync" -c "$CONF"
    result=$?
    if [ "$AIRPLAY_MUSIC_LED" = 1 ]; then
        "$DIR/voice-watch" inactive
    fi
    return "$result"
}
run_forever /tmp/airplay.log run_shairport &

# 就绪检查：nqptp 在运行（AirPlay 2）、shairport-sync 在监听 7000（AirPlay 1 为 5000）、
# 小爱的 mediaplayer 服务已就绪，然后播放一次提示音
is_ready() {
    if [ -x "$DIR/nqptp" ]; then
        pidof nqptp > /dev/null || return 1
    fi
    netstat -lnt 2>/dev/null | grep -qE ':(7000|5000) ' || return 1
    ubus list mediaplayer > /dev/null 2>&1
}

play_ready_sound() (
    mixer() { LC_ALL=C amixer -c 0 "$1" name=mysoftvol ${2:+"$2"}; }
    mixer_values() { sed -n 's/^[[:space:]]*: values=//p'; }

    if [ -n "$READY_SOUND_VOLUME" ] && command -v amixer > /dev/null 2>&1; then
        control=$(mixer cget 2>/dev/null)
        original=$(printf '%s\n' "$control" | mixer_values)
        # 用原始数值保存和恢复各声道，只压低超过上限的声道。
        limited=$(printf '%s\n' "$control" | awk -v percent="$READY_SOUND_VOLUME" -v values="$original" '
            /type=INTEGER,/ && /,min=[0-9]+,max=[0-9]+,/ &&
            percent ~ /^[0-9]+$/ && percent <= 100 && values ~ /^[0-9]+(,[0-9]+)*$/ {
                split($0, fields, ",")
                for (i in fields) {
                    if (fields[i] ~ /^min=/) min = substr(fields[i], 5)
                    if (fields[i] ~ /^max=/) max = substr(fields[i], 5)
                }
                limit = int(min + (max - min) * percent / 100)
                count = split(values, channels, ",")
                for (i = 1; i <= count; i++) {
                    value = channels[i] + 0
                    printf "%s%d", (i == 1 ? "" : ","), (value > limit ? limit : value)
                }
            }
        ')
        if [ -n "$limited" ] && [ "$limited" != "$original" ]; then
            restore_volume() {
                current=$(mixer cget 2>/dev/null | mixer_values)
                if [ "$current" = "$limited" ]; then
                    mixer cset "$original" > /dev/null 2>&1 || echo '无法恢复提示音前的系统音量' >&2
                fi
            }
            trap 'restore_volume' 0
            trap 'exit 130' INT
            trap 'exit 143' TERM
            mixer cset "$limited" > /dev/null 2>&1 || echo '无法临时降低提示音音量' >&2
        fi
    fi
    miplayer --file "$READY_SOUND" > /dev/null 2>&1
)

while ! is_ready; do
    sleep 2
done
echo "AirPlay 已就绪"
if [ -n "$READY_SOUND" ] && [ -f "$READY_SOUND" ]; then
    play_ready_sound
fi

wait
