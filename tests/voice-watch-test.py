"""Host-side regression checks for the voice watcher (Linux, gcc, Python 3)."""

import json
import os
import subprocess
import tempfile
import time
from pathlib import Path


def eventually(condition, timeout=4):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if condition():
            return
        time.sleep(0.05)
    raise AssertionError("timed out waiting for watcher state")


def main():
    source = Path(__file__).resolve().parents[1] / "airplay2" / "voice-watch.c"
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        runtime = root / "runtime"
        logs = root / "logs"
        (logs / "mico_aivs_lab").mkdir(parents=True)
        event = logs / "mico_aivs_lab" / "event.log"
        event.write_text('{"namespace":"SpeechWakeup"}\n')
        instruction = logs / "mico_aivs_lab" / "instruction.log"
        instruction.touch()
        calls = root / "calls"
        for name in ("show", "shut"):
            path = root / name
            path.write_text(f"#!/bin/sh\nprintf '{name} %s %s\\n' \"$1\" \"$LED_PARENT\" >> '{calls}'\n")
            path.chmod(0o700)
        context = root / "context"
        queries = root / "queries"
        blocked_query = root / "blocked-query"
        ubus = root / "ubus"
        ubus.write_text(
            '#!/bin/sh\n'
            '[ "$*" = "call mediaplayer player_get_context {}" ] || exit 2\n'
            f"printf 'query\\n' >> '{queries}'\n"
            f"[ ! -f '{blocked_query}' ] || exec sleep 10\n"
            f"cat '{context}'\n"
        )
        ubus.chmod(0o700)

        def set_context(status, is_tts=None):
            info = {"status": status, "volume": 68, "origin_volume": 68}
            if is_tts is not None:
                info["is_tts"] = is_tts
            temporary = context.with_suffix(".new")
            temporary.write_text(json.dumps({"code": 0, "info": json.dumps(info)}) + "\n")
            temporary.replace(context)

        def query_count():
            return len(queries.read_text().splitlines()) if queries.exists() else 0

        set_context(3)
        executable = root / "voice-watch"
        subprocess.run([
            "gcc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-O2",
            f'-DVOICE_DIR="{runtime}"', f'-DVOICE_LOG_ROOT="{logs}"',
            f'-DLED_SHOW="{root / "show"}"', f'-DLED_SHUT="{root / "shut"}"',
            f'-DUBUS_PATH="{ubus}"',
            str(source), "-o", str(executable), "-lrt",
        ], check=True)
        env = dict(os.environ, AIRPLAY_VOICE_DUCK="1", AIRPLAY_MUSIC_LED="1",
                   AIRPLAY_DUCK_GAIN="23")
        disabled = dict(env, AIRPLAY_VOICE_DUCK="0", AIRPLAY_MUSIC_LED="0")
        for command in ("watch", "active", "inactive"):
            subprocess.run([executable, command], env=disabled, check=True)
        assert not runtime.exists(), "disabled feature created runtime state"
        lease = runtime / "duck"
        active = runtime / "active"

        def hook(action):
            subprocess.run([executable, action], env=env, check=True)

        def count(action):
            return calls.read_text().count(f"{action} 14 xiaoai-airplay") if calls.exists() else 0

        def append(text):
            with event.open("a") as stream:
                stream.write(text)

        watch = subprocess.Popen([executable, "watch"], env=env)
        try:
            eventually(lambda: (runtime / "watch.lock").exists())
            hook("active")
            eventually(lambda: count("show") == 1)
            assert active.exists() and not lease.exists(), "historical wake event replayed"
            append('{"namespace": "SpeechWakeup"')
            time.sleep(0.3)
            assert not lease.exists(), "partial line interpreted"
            append('}\n')
            eventually(lease.exists)
            expiry, gain = map(int, lease.read_text().split())
            assert gain == 23 and expiry > time.monotonic_ns() // 1_000_000
            append('{"namespace": "Dialog", "name": "Finish"}\n')
            time.sleep(0.6)
            assert lease.exists() and count("show") == 1
            append('{"name":"DuplexRecognizeStarted"}\n')
            time.sleep(1.3)
            assert lease.exists(), "second wake did not cancel release"
            event.rename(event.with_suffix(".old"))
            event.write_text('{"name":"ExitContinuousDialog"}\n')
            eventually(lambda: not lease.exists() and count("show") == 2)
            hook("inactive")
            eventually(lambda: count("shut") == 1)
            assert not active.exists()
            hook("active")
            eventually(lambda: count("show") == 3)
            append('{"namespace":"SpeechWakeup"}\n')
            eventually(lease.exists)
            watch.kill()
            watch.wait()
            expiry, _ = map(int, lease.read_text().split())
            assert expiry <= time.monotonic_ns() // 1_000_000 + 1200
            watch = subprocess.Popen([executable, "watch"], env=env)
            eventually(lambda: count("show") == 4 and not lease.exists())
        finally:
            if watch.poll() is None:
                watch.terminate()
                watch.wait(timeout=4)
        assert not lease.exists()
        # The context API identifies actual TTS playback in both conversation modes.
        # Test long streamed answers, fresh wakeups, and invalid context replies.
        watch = subprocess.Popen([executable, "watch"], env=dict(env, AIRPLAY_MUSIC_LED="0"))
        try:
            time.sleep(0.4)
            idle_queries = query_count()
            time.sleep(0.6)
            assert query_count() == idle_queries, "idle watcher polls mediaplayer"

            # Finish may arrive while a streamed answer is still being generated.
            append('{"header":{"namespace":"SpeechWakeup","name":"Wakeup","id":"first"}}\n')
            eventually(lease.exists)
            with instruction.open("a") as stream:
                stream.write('{"header":{"namespace":"SpeechSynthesizer","name":"SpeakStream","dialog_id":"first"}}\n')
                stream.write('{"header":{"namespace":"Dialog","name":"Finish","dialog_id":"first"}}\n')
            time.sleep(1.8)
            assert lease.exists(), "TTS expected but Dialog.Finish restored volume before playback"
            set_context(1, 1)
            before = query_count()
            eventually(lambda: query_count() >= before + 2)
            time.sleep(1.8)
            assert lease.exists(), "volume restored during TTS playback"

            # A hanging ubus call must leave the lease heartbeat running.
            blocked_query.touch()
            time.sleep(1.8)
            expiry, _ = map(int, lease.read_text().split())
            assert expiry > time.monotonic_ns() // 1_000_000, "ubus delayed lease renewal"
            blocked_query.unlink()

            # An unreadable reply cannot mean TTS finished.
            context.write_text('{"code":0,"info":"malformed"}\n')
            before = query_count()
            eventually(lambda: query_count() >= before + 2)
            assert lease.exists(), "malformed context restored volume"
            # An idle OH2P can report status=0 after TTS, even though a
            # previous native media session returned status=3.
            set_context(0)
            eventually(lambda: not lease.exists())

            # A fresh wakeup must discard the prior conversation's TTS evidence.
            append('{"header":{"namespace":"SpeechWakeup","name":"Wakeup","id":"second"}}\n')
            eventually(lease.exists)
            set_context(1, 1)
            before = query_count()
            eventually(lambda: query_count() >= before + 2)
            append('{"header":{"namespace":"SpeechWakeup","name":"Wakeup","id":"third"}}\n')
            # The interrupted previous answer stops before the new answer begins.
            set_context(3)
            time.sleep(1.8)
            assert lease.exists(), "old TTS stopped after new wakeup and incorrectly restored volume"
            with instruction.open("a") as stream:
                stream.write('{"header":{"namespace":"SpeechSynthesizer","name":"Speak","dialog_id":"third"}}\n')
            set_context(1, 1)
            before = query_count()
            eventually(lambda: query_count() >= before + 2)
            # Non-TTS media playback is also a valid end state after TTS.
            set_context(1)
            eventually(lambda: not lease.exists())
            append('{"header":{"namespace":"SpeechWakeup","name":"Wakeup","id":"fourth"}}\n')
            eventually(lease.exists)
            with instruction.open("a") as stream:
                stream.write('{"header":{"namespace":"SpeechSynthesizer","name":"Speak","dialog_id":"fourth"}}\n')
            set_context(1, 1)
            before = query_count()
            eventually(lambda: query_count() >= before + 2)
            set_context(3)
            eventually(lambda: not lease.exists())
        finally:
            if watch.poll() is None:
                watch.terminate()
                watch.wait(timeout=4)
        # Parent lifetime is independent of the immediate process supervisor.
        owner = subprocess.Popen(["sleep", "30"])
        parent_env = dict(env, AIRPLAY_WATCH_PARENT=str(owner.pid), AIRPLAY_MUSIC_LED="0")
        watch = subprocess.Popen([executable, "watch"], env=parent_env)
        try:
            time.sleep(0.3)
            append('{"namespace":"SpeechWakeup"}\n')
            eventually(lease.exists)
            owner.terminate()
            owner.wait(timeout=4)
            assert watch.wait(timeout=4) == 0
            assert not lease.exists()
        finally:
            for process in (owner, watch):
                if process.poll() is None:
                    process.terminate()
                    process.wait(timeout=4)


if __name__ == "__main__":
    main()
    print("voice-watch tests passed")
