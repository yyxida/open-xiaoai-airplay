#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef VOICE_DIR
#define VOICE_DIR "/tmp/airplay-voice"
#endif
#ifndef VOICE_LOG_ROOT
#define VOICE_LOG_ROOT "/tmp"
#endif
#ifndef LED_SHOW
#define LED_SHOW "/bin/show_led"
#endif
#ifndef LED_SHUT
#define LED_SHUT "/bin/shut_led"
#endif
#ifndef UBUS_PATH
#define UBUS_PATH "ubus"
#endif

#define DUCK_FILE VOICE_DIR "/duck"
#define ACTIVE_FILE VOICE_DIR "/active"
#define LED_FILE VOICE_DIR "/led-on"
#define LOCK_FILE VOICE_DIR "/watch.lock"
#define POLL_MS 200
#define RELEASE_MS 1500
#define MAX_HOLD_MS 60000
#define LEASE_MS 1200
#define CONTEXT_POLL_MS 400
#define CONTEXT_TIMEOUT_MS 800
#define TTS_START_GRACE_MS 5000

static volatile sig_atomic_t stopping;

static void on_signal(int signal_number) {
    (void)signal_number;
    stopping = 1;
}

static uint64_t now_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        return 0;
    return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static bool enabled(const char *name) {
    const char *value = getenv(name);
    return value && !strcmp(value, "1");
}

static unsigned duck_gain(void) {
    const char *value = getenv("AIRPLAY_DUCK_GAIN");
    char *end;
    if (value && *value) {
        errno = 0;
        long gain = strtol(value, &end, 10);
        if (!errno && !*end && gain >= 0 && gain <= 100)
            return (unsigned)gain;
    }
    return 20;
}

static pid_t watch_parent(void) {
    const char *value = getenv("AIRPLAY_WATCH_PARENT");
    char *end;
    if (value && *value) {
        errno = 0;
        long parent = strtol(value, &end, 10);
        if (!errno && !*end && parent > 1 && parent <= INT32_MAX)
            return (pid_t)parent;
    }
    return getppid();
}

static bool prepare_dir(void) {
    struct stat info;
    if (mkdir(VOICE_DIR, 0700) && errno != EEXIST)
        return false;
    return lstat(VOICE_DIR, &info) == 0 && S_ISDIR(info.st_mode) &&
           info.st_uid == geteuid() && !(info.st_mode & 077);
}

static bool write_state(const char *path, const char *text) {
    char temporary[sizeof(VOICE_DIR) + 24];
    snprintf(temporary, sizeof(temporary), "%s/.state.XXXXXX", VOICE_DIR);
    int fd = mkstemp(temporary);
    if (fd < 0)
        return false;
    size_t remaining = strlen(text);
    bool ok = true;
    while (remaining) {
        ssize_t written = write(fd, text, remaining);
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0) {
            ok = false;
            break;
        }
        remaining -= (size_t)written;
        text += written;
    }
    if (close(fd) < 0)
        ok = false;
    if (ok)
        ok = rename(temporary, path) == 0;
    if (!ok)
        unlink(temporary);
    return ok;
}

struct voice_events {
    bool start;
    bool end;
    bool speak;
};

/* The firmware logs may surround JSON fields with timestamp/text prefixes. */
static bool field_is(const char *line, const char *key, const char *value) {
    const char *p = line;
    size_t key_length = strlen(key), value_length = strlen(value);
    while ((p = strchr(p, '"'))) {
        ++p;
        if (strncmp(p, key, key_length) || p[key_length] != '"')
            continue;
        p += key_length + 1;
        p += strspn(p, " \t\r");
        if (*p != ':')
            continue;
        ++p;
        p += strspn(p, " \t\r");
        if (*p == '"' && !strncmp(p + 1, value, value_length) &&
            p[value_length + 1] == '"')
            return true;
    }
    return false;
}

static void inspect_line(const char *line, struct voice_events *events) {
    if ((field_is(line, "name", "Finish") && field_is(line, "namespace", "Dialog")) ||
        field_is(line, "name", "ExitContinuousDialog"))
        events->end = true;
    else if (field_is(line, "namespace", "SpeechWakeup") ||
             field_is(line, "name", "DuplexRecognizeStarted") || strstr(line, "唤醒词"))
        events->start = true;
    if (field_is(line, "namespace", "SpeechSynthesizer") &&
        (field_is(line, "name", "Speak") || field_is(line, "name", "SpeakStream")))
        events->speak = true;
}

/* ubus wraps the media context as a JSON string in its top-level info field. */
static const char *skip_space(const char *p) {
    return p + strspn(p, " \t\r\n");
}

static const char *string_end(const char *p) {
    if (*p++ != '"')
        return NULL;
    while (*p && *p != '"') {
        if (*p == '\\' && !*++p)
            return NULL;
        ++p;
    }
    return *p ? p + 1 : NULL;
}

static bool object_field(const char *object, const char *key, const char **value) {
    const char *p = skip_space(object);
    if (*p++ != '{')
        return false;
    unsigned depth = 1;
    *value = NULL;
    while (*p && depth) {
        if (*p == '"') {
            const char *end = string_end(p);
            if (!end)
                return false;
            const char *next = skip_space(end);
            if (depth == 1 && *next == ':' && (size_t)(end - p - 2) == strlen(key) &&
                !memcmp(p + 1, key, strlen(key)))
                *value = skip_space(next + 1);
            p = end;
        } else {
            if (*p == '{' || *p == '[')
                ++depth;
            else if (*p == '}' || *p == ']')
                --depth;
            ++p;
        }
    }
    return depth == 0 && !*skip_space(p);
}

static bool integer_field(const char *p, int *value) {
    if (!p || (*p < '0' || *p > '9'))
        return false;
    char *end;
    errno = 0;
    long number = strtol(p, &end, 10);
    if (errno || number > INT32_MAX || !strchr(",}", *skip_space(end)) || !*skip_space(end))
        return false;
    *value = (int)number;
    return true;
}

enum tts_state { TTS_UNKNOWN, TTS_IDLE, TTS_ACTIVE };

static enum tts_state context_state(const char *reply) {
    const char *code, *info;
    int number;
    if (!object_field(reply, "code", &code) || !integer_field(code, &number) || number != 0 ||
        !object_field(reply, "info", &info) || !info || *info != '"' || !string_end(info))
        return TTS_UNKNOWN;
    char context[8192];
    size_t used = 0;
    for (const char *p = info + 1; *p != '"'; ++p) {
        char c = *p;
        if (c == '\\') {
            c = *++p;
            if (c == 'n' || c == 'r' || c == 't')
                c = ' ';
            else if (c != '"' && c != '\\' && c != '/')
                return TTS_UNKNOWN;
        }
        if (used == sizeof(context) - 1)
            return TTS_UNKNOWN;
        context[used++] = c;
    }
    context[used] = '\0';
    const char *status, *tts;
    // OH2P reports both 0 and 3 after TTS, depending on the preceding media state.
    if (!object_field(context, "status", &status) || !integer_field(status, &number) ||
        number > 3 || !object_field(context, "is_tts", &tts))
        return TTS_UNKNOWN;
    if (!tts)
        return TTS_IDLE;
    if (!integer_field(tts, &number) || number > 1)
        return TTS_UNKNOWN;
    return number ? TTS_ACTIVE : TTS_IDLE;
}

struct context_query {
    pid_t child;
    int fd;
    uint64_t deadline;
    unsigned generation;
    size_t used;
    bool invalid;
    char output[16384];
};

static bool start_context_query(struct context_query *query, uint64_t now, unsigned generation) {
    int fds[2];
    if (pipe(fds) != 0)
        return false;
    if (fcntl(fds[0], F_SETFL, O_NONBLOCK) < 0 || fcntl(fds[0], F_SETFD, FD_CLOEXEC) < 0) {
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    pid_t child = fork();
    if (child == 0) {
        close(fds[0]);
        if (dup2(fds[1], STDOUT_FILENO) < 0)
            _exit(127);
        close(fds[1]);
        execlp(UBUS_PATH, UBUS_PATH, "call", "mediaplayer", "player_get_context", "{}", (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    if (child < 0) {
        close(fds[0]);
        return false;
    }
    *query = (struct context_query){.child = child, .fd = fds[0],
        .deadline = now + CONTEXT_TIMEOUT_MS, .generation = generation};
    return true;
}

static void read_context_output(struct context_query *query) {
    char buffer[1024];
    for (unsigned chunks = 0; chunks < 16; ++chunks) {
        ssize_t length = read(query->fd, buffer, sizeof(buffer));
        if (length <= 0)
            break;
        if ((size_t)length >= sizeof(query->output) - query->used) {
            query->invalid = true;
            break;
        }
        memcpy(query->output + query->used, buffer, (size_t)length);
        query->used += (size_t)length;
    }
}

static bool poll_context_query(struct context_query *query, uint64_t now, enum tts_state *state) {
    if (!query->child)
        return false;
    read_context_output(query);
    int status;
    pid_t done = waitpid(query->child, &status, WNOHANG);
    if (done == 0) {
        if (query->invalid || now >= query->deadline) {
            query->invalid = true;
            kill(query->child, SIGKILL);
        }
        return false;
    }
    if (done < 0 && errno == EINTR)
        return false;
    if (done > 0)
        read_context_output(query);
    close(query->fd);
    query->child = 0;
    query->output[query->used] = '\0';
    *state = done > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0 && !query->invalid
                 ? context_state(query->output) : TTS_UNKNOWN;
    return true;
}

struct log_tail {
    const char *path;
    dev_t device;
    ino_t inode;
    off_t offset;
    bool seen;
    bool discard;
    size_t used;
    size_t anchor_length;
    char anchor[32];
    char line[8192];
};

static void poll_log(struct log_tail *tail, struct voice_events *events, bool prime) {
    int fd = open(tail->path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return;
    struct stat info;
    if (fstat(fd, &info) < 0 || !S_ISREG(info.st_mode)) {
        close(fd);
        return;
    }
    char anchor[sizeof(tail->anchor)];
    bool changed = tail->anchor_length &&
        (pread(fd, anchor, tail->anchor_length, tail->offset - (off_t)tail->anchor_length) !=
             (ssize_t)tail->anchor_length ||
         memcmp(anchor, tail->anchor, tail->anchor_length));
    if (!tail->seen || tail->device != info.st_dev || tail->inode != info.st_ino ||
        info.st_size < tail->offset || changed) {
        tail->device = info.st_dev;
        tail->inode = info.st_ino;
        tail->offset = prime ? info.st_size : 0;
        tail->seen = true;
        tail->discard = false;
        tail->used = 0;
        tail->anchor_length = 0;
        /* Do not interpret the continuation of a historical partial line. */
        char last;
        if (prime && tail->offset > 0 &&
            pread(fd, &last, 1, tail->offset - 1) == 1 && last != '\n')
            tail->discard = true;
    }
    if (lseek(fd, tail->offset, SEEK_SET) < 0) {
        close(fd);
        return;
    }
    /* Bound each poll; a busy log must not delay expiry or other sources. */
    char buffer[4096];
    for (unsigned chunk = 0; !prime && chunk < 16; ++chunk) {
        ssize_t length = read(fd, buffer, sizeof(buffer));
        if (length <= 0)
            break;
        tail->offset += length;
        for (ssize_t i = 0; i < length; ++i) {
            if (buffer[i] == '\n') {
                if (!tail->discard) {
                    tail->line[tail->used] = '\0';
                    inspect_line(tail->line, events);
                }
                tail->used = 0;
                tail->discard = false;
            } else if (!tail->discard) {
                if (tail->used < sizeof(tail->line) - 1)
                    tail->line[tail->used++] = buffer[i];
                else
                    tail->discard = true;
            }
        }
    }
    size_t length = tail->offset < (off_t)sizeof(tail->anchor)
                        ? (size_t)tail->offset : sizeof(tail->anchor);
    if (length && pread(fd, tail->anchor, length, tail->offset - (off_t)length) == (ssize_t)length)
        tail->anchor_length = length;
    else
        tail->anchor_length = 0;
    close(fd);
}

static pid_t run_led(bool on) {
    pid_t child = fork();
    if (child == 0) {
        setenv("LED_PARENT", "xiaoai-airplay", 1);
        const char *program = on ? LED_SHOW : LED_SHUT;
        execl(program, program, "14", (char *)NULL);
        _exit(127);
    }
    return child;
}

static int watch(void) {
    bool duck = enabled("AIRPLAY_VOICE_DUCK"), music_led = enabled("AIRPLAY_MUSIC_LED");
    if (!duck && !music_led)
        return 0;
    int lock = open(LOCK_FILE, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) < 0) {
        if (lock >= 0)
            close(lock);
        return 1;
    }
    struct sigaction action = {0};
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    unlink(DUCK_FILE);

    struct log_tail logs[] = {
        {.path = VOICE_LOG_ROOT "/mico_aivs_lab/event.log"},
        {.path = VOICE_LOG_ROOT "/mico_aivs_lab/instruction.log"},
        {.path = VOICE_LOG_ROOT "/open-xiaoai/monitor.log"},
    };
    struct voice_events ignored = {0};
    for (size_t i = 0; i < sizeof(logs) / sizeof(logs[0]); ++i)
        poll_log(&logs[i], &ignored, true);

    unsigned gain = duck_gain();
    uint64_t hold_until = 0, release_at = 0;
    uint64_t next_context_at = 0, last_speak_at = 0;
    unsigned generation = 0, idle_samples = 0;
    bool tts_expected = false, tts_seen = false, idle_seen = false;
    enum tts_state tts = TTS_UNKNOWN;
    struct context_query query = {0};
    bool voice = false, led_on = access(LED_FILE, F_OK) == 0, restore_led = led_on;
    bool led_target = false;
    uint64_t led_deadline = 0, retry_led_at = 0;
    pid_t led_child = 0, parent = watch_parent();
    while (!stopping && (parent == 1 || kill(parent, 0) == 0 || errno == EPERM)) {
        struct voice_events events = {0};
        for (size_t i = 0; i < sizeof(logs) / sizeof(logs[0]); ++i)
            poll_log(&logs[i], &events, false);
        uint64_t now = now_ms();
        if (events.start || (events.speak && !voice)) {
            voice = true;
            hold_until = now + MAX_HOLD_MS;
            release_at = 0;
            next_context_at = now;
            last_speak_at = 0;
            tts_expected = tts_seen = idle_seen = false;
            idle_samples = 0;
            tts = TTS_UNKNOWN;
            ++generation;
        }
        if (voice && events.speak) {
            tts_expected = true;
            last_speak_at = now;
            idle_samples = 0;
        }
        if (voice && events.end)
            release_at = now + RELEASE_MS;

        enum tts_state result;
        if (poll_context_query(&query, now, &result) && voice && query.generation == generation) {
            tts = result;
            if (tts == TTS_ACTIVE) {
                if (tts_expected || idle_seen)
                    tts_seen = true;
                idle_samples = 0;
            } else if (tts == TTS_IDLE) {
                idle_seen = true;
                if (idle_samples < 2)
                    ++idle_samples;
            } else {
                idle_samples = 0;
            }
        }
        if (voice && !query.child && now >= next_context_at) {
            start_context_query(&query, now, generation);
            next_context_at = now + CONTEXT_POLL_MS;
        }

        /* Dialog.Finish can precede the last audible TTS frame by many seconds.
         * Keep ducking through actual playback and require two valid idle polls.
         * A new wake clears prior playback evidence, including in-flight replies. */
        bool playback_finished = tts_seen && idle_samples >= 2;
        bool no_reply_finished = release_at && now >= release_at && !tts_expected &&
                                 !tts_seen && tts != TTS_ACTIVE;
        bool missed_short_reply = tts_expected && !tts_seen && idle_samples >= 2 &&
                                  release_at && now >= release_at &&
                                  now - last_speak_at >= TTS_START_GRACE_MS;
        if (voice && (now >= hold_until || playback_finished || no_reply_finished || missed_short_reply)) {
            voice = false;
            restore_led = true;
        }
        if (duck && voice) {
            uint64_t expiry = now + LEASE_MS;
            if (hold_until < expiry)
                expiry = hold_until;
            char lease[40];
            snprintf(lease, sizeof(lease), "%" PRIu64 " %u\n", expiry, gain);
            write_state(DUCK_FILE, lease);
        } else {
            unlink(DUCK_FILE);
        }

        if (led_child > 0) {
            int status;
            pid_t completed = waitpid(led_child, &status, WNOHANG);
            if (completed == led_child) {
                if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                    led_on = led_target;
                    if (led_on)
                        write_state(LED_FILE, "1\n");
                    else
                        unlink(LED_FILE);
                } else {
                    restore_led = true;
                    retry_led_at = now + 1000;
                }
                led_child = 0;
            } else if (completed < 0 && errno == ECHILD) {
                led_child = 0;
                restore_led = true;
                retry_led_at = now + 1000;
            } else if (now >= led_deadline) {
                kill(led_child, SIGKILL);
            }
        }
        if (music_led && !voice && !led_child && now >= retry_led_at) {
            bool active = access(ACTIVE_FILE, F_OK) == 0;
            if (active != led_on || (restore_led && active)) {
                led_child = run_led(active);
                if (led_child > 0) {
                    led_target = active;
                    led_deadline = now + 2000;
                    restore_led = false;
                } else {
                    led_child = 0;
                    retry_led_at = now + 1000;
                }
            } else {
                restore_led = false;
            }
        }
        struct timespec pause = {0, POLL_MS * 1000000L};
        nanosleep(&pause, NULL);
    }
    unlink(DUCK_FILE);
    if (query.child > 0) {
        kill(query.child, SIGKILL);
        close(query.fd);
        while (waitpid(query.child, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (led_child > 0) {
        kill(led_child, SIGTERM);
        waitpid(led_child, NULL, WNOHANG);
    }
    if (music_led && led_on && !voice) {
        pid_t child = run_led(false);
        if (child > 0) {
            int status;
            /* Don't wait indefinitely for a firmware command on shutdown. */
            for (unsigned i = 0; i < 10; ++i) {
                if (waitpid(child, &status, WNOHANG) == child) {
                    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
                        unlink(LED_FILE);
                    child = 0;
                    break;
                }
                struct timespec pause = {0, 50000000L};
                nanosleep(&pause, NULL);
            }
            if (child > 0)
                kill(child, SIGTERM);
        }
    }
    close(lock);
    return 0;
}

int main(int argc, char **argv) {
    const char *command = argc == 2 ? argv[1] : "watch";
    if (argc > 2 || (strcmp(command, "watch") && strcmp(command, "active") &&
                     strcmp(command, "inactive")))
        return 2;
    if ((!strcmp(command, "watch") && !enabled("AIRPLAY_VOICE_DUCK") &&
         !enabled("AIRPLAY_MUSIC_LED")) ||
        (strcmp(command, "watch") && !enabled("AIRPLAY_MUSIC_LED")))
        return 0;
    umask(077);
    if (!prepare_dir()) {
        fprintf(stderr, "voice-watch: unsafe or unavailable runtime directory\n");
        return 1;
    }
    if (!strcmp(command, "active"))
        return write_state(ACTIVE_FILE, "1\n") ? 0 : 1;
    if (!strcmp(command, "inactive"))
        return (unlink(ACTIVE_FILE) == 0 || errno == ENOENT) ? 0 : 1;
    return watch();
}
