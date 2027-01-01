// Native audio capture and tinyasr session bridge for the Blood overlay.
// Loads the gzipped models, records mono 16 kHz audio through PulseAudio /
// PipeWire, feeds the live recognizer and exposes a small mutex-protected
// snapshot (text, language, status, levels and equalizer bars) to Blood.
#define _GNU_SOURCE
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <pulse/error.h>
#include <pulse/simple.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#include "tinyasr.h"
#include "tinylid.h"

#include "audio_shim.h"

#define TASR_BARS 5
#define TASR_COMMIT_CAP 16384
#define TASR_PARTIAL_CAP 2048
#define TASR_LANG_MAX 64
#define TASR_PATH_CAP 1024
#define TASR_CHUNK_SAMPLES 640u
#define TASR_AUTO_DETECT_CHUNKS 44u
#define TASR_AUTO_SHORT_CHUNKS 12u
#define TASR_AUTO_PAUSE_CHUNKS 15u
#define TASR_AUTO_END_SILENCE_CHUNKS 25u
#define TASR_AUTO_PREROLL_CHUNKS 4u
#define TASR_AUTO_RETRY_CHUNKS 25u
#define TASR_AUTO_BUF_MAX_SAMPLES (30u * 16000u)
#define TASR_CATALOG_MAX 128
#define TASR_NAME_CAP 128
#define TASR_DEFAULT_ASR "en-es-it-pt.tzf.gz"
#define TASR_VAD_NAME "silero_vad.onnx.gz"
#define TASR_LID_NAME "tinylid.bin.gz"
#define TASR_PARA_NAME "tinypar.tpar.gz"
#define TASR_CATALOG_URL "https://huggingface.co/api/models/TelegramMessenger/TinyASR/tree/main/models"
#define TASR_DOWNLOAD_BASE "https://huggingface.co/TelegramMessenger/TinyASR/resolve/main/models/"

typedef struct {
    pthread_mutex_t mu;
    char committed[TASR_COMMIT_CAP];
    size_t committed_len;
    char partial[TASR_PARTIAL_CAP];
    char status[64];
    char error[512];
    char lang[32];
    char langs[TASR_LANG_MAX][32];
    int lang_count;
    float level;
    float bars[TASR_BARS];
    int speaking;
    int speak_hold;
    float eou;
    uint64_t rev;
    uint64_t meta_rev;
} Shared;

static Shared g = { .mu = PTHREAD_MUTEX_INITIALIZER };

static tinyasr_models *g_models = NULL;
static TinylidModel *g_lid = NULL;
static pthread_t g_thread;
static atomic_int g_running = 0;
static atomic_int g_paused = 0;
static int g_thread_live = 0;

static char g_asr_path[TASR_PATH_CAP] = "en-es-it-pt.tzf.gz";
static char g_vad_path[TASR_PATH_CAP] = "silero_vad.onnx.gz";
static char g_lid_path[TASR_PATH_CAP] = "tinylid.bin.gz";
static char g_loaded_asr[TASR_PATH_CAP] = "";

// Return buffers used by the getters (called only from the UI thread).
static char g_ret_status[128];
static char g_ret_error[640];
static char g_ret_lang[64];
static char g_snap_committed[TASR_COMMIT_CAP];
static char g_snap_partial[TASR_PARTIAL_CAP];

static void meta_changed_locked(void) {
    g.meta_rev++;
}

static void set_status(const char *s) {
    pthread_mutex_lock(&g.mu);
    snprintf(g.status, sizeof g.status, "%s", s ? s : "");
    meta_changed_locked();
    pthread_mutex_unlock(&g.mu);
}

static void set_error_status(const char *status, const char *error) {
    pthread_mutex_lock(&g.mu);
    if (status) {
        snprintf(g.status, sizeof g.status, "%s", status);
    }
    if (error) {
        snprintf(g.error, sizeof g.error, "%s", error);
    }
    meta_changed_locked();
    pthread_mutex_unlock(&g.mu);
}

static void reset_transcript(void) {
    pthread_mutex_lock(&g.mu);
    g.committed[0] = 0;
    g.committed_len = 0;
    g.partial[0] = 0;
    g.eou = 0.0f;
    g.rev++;
    pthread_mutex_unlock(&g.mu);
}

static void reset_levels(void) {
    pthread_mutex_lock(&g.mu);
    g.level = 0.0f;
    g.speaking = 0;
    g.speak_hold = 0;
    for (int i = 0; i < TASR_BARS; i++) {
        g.bars[i] = 0.0f;
    }
    pthread_mutex_unlock(&g.mu);
}

// ---------------------------------------------------------- global typing ----
// Confirmed speech is also typed at the active caret of the focused app.
// A dedicated worker spawns the installed `wtype` helper for each committed
// chunk, ending every chunk with a separating space so spaces are preserved
// across invocations in Chromium. Queues are dropped whenever the overlay holds
// keyboard focus, the session changes or output is switched off, so stale text
// is never replayed.

typedef struct OutItem {
    char *text;
    struct OutItem *next;
} OutItem;

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    OutItem *head;
    OutItem *tail;
    int enabled;
    int paused;
    int stop;
    int available;
    char error[256];
    unsigned long gen;
    pid_t child;
    char wtype_path[TASR_PATH_CAP];
} OutState;

static OutState g_out = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .cv = PTHREAD_COND_INITIALIZER,
    .enabled = 1,
    .paused = 0,
    .stop = 0,
    .available = 1,
    .error = "",
    .gen = 1,
    .child = 0,
    .wtype_path = "",
};

static pthread_t g_out_thread;
static int g_out_thread_live = 0;
static char g_ret_out_error[320];

extern char **environ;

static void out_set_error_locked(const char *msg) {
    snprintf(g_out.error, sizeof g_out.error, "%s", msg ? msg : "");
}

static int out_find_wtype(char *out, size_t cap) {
    const char *path = getenv("PATH");
    if (!path || !*path) {
        path = "/usr/local/bin:/usr/bin:/bin";
    }
    const char *p = path;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t n = colon ? (size_t)(colon - p) : strlen(p);
        if (n == 0) {
            if (access("./wtype", X_OK) == 0) {
                snprintf(out, cap, "./wtype");
                return 1;
            }
        } else if (n + 6u < cap) {
            memcpy(out, p, n);
            memcpy(out + n, "/wtype", 7);
            if (access(out, X_OK) == 0) {
                return 1;
            }
        }
        if (!colon) {
            break;
        }
        p = colon + 1;
    }
    return 0;
}

static void out_check_available_locked(void) {
    char path[TASR_PATH_CAP];
    if (out_find_wtype(path, sizeof path)) {
        snprintf(g_out.wtype_path, sizeof g_out.wtype_path, "%s", path);
        g_out.available = 1;
        if (strncmp(g_out.error, "wtype not found", 15) == 0) {
            g_out.error[0] = 0;
        }
    } else {
        g_out.wtype_path[0] = 0;
        g_out.available = 0;
        out_set_error_locked("wtype not found in PATH");
    }
}

static void out_drop_queue_locked(void) {
    OutItem *it = g_out.head;
    while (it) {
        OutItem *next = it->next;
        free(it->text);
        free(it);
        it = next;
    }
    g_out.head = NULL;
    g_out.tail = NULL;
}

static pid_t out_reset_locked(void) {
    out_drop_queue_locked();
    g_out.gen++;
    pid_t pid = g_out.child;
    g_out.child = 0;
    return pid;
}

static void out_reset_all(void) {
    pthread_mutex_lock(&g_out.mu);
    pid_t pid = out_reset_locked();
    pthread_cond_broadcast(&g_out.cv);
    pthread_mutex_unlock(&g_out.mu);
    if (pid > 0) {
        kill(pid, SIGTERM);
    }
}

static void out_enqueue_commit(const char *text, size_t len) {
    if (!text || len == 0) {
        return;
    }
    // Chromium on COSMIC drops a leading space typed by a fresh wtype
    // invocation. Carry the word separator as a trailing space instead, which
    // survives both fresh and repeated invocations.
    size_t start = 0;
    while (start < len && (text[start] == ' ' || text[start] == '\t')) {
        start++;
    }
    if (start >= len) {
        return;
    }
    size_t body = len - start;
    char last = text[len - 1];
    int add_space = last != ' ' && last != '\n' && last != '\r' && last != '\t';
    size_t n = body + (add_space ? 1u : 0u);
    char *copy = (char *)malloc(n + 1u);
    if (!copy) {
        return;
    }
    memcpy(copy, text + start, body);
    if (add_space) {
        copy[body] = ' ';
    }
    copy[n] = 0;

    OutItem *item = (OutItem *)malloc(sizeof *item);
    if (!item) {
        free(copy);
        return;
    }
    item->text = copy;
    item->next = NULL;

    pthread_mutex_lock(&g_out.mu);
    if (!g_out.enabled || g_out.paused || g_out.stop || !g_out.available) {
        pthread_mutex_unlock(&g_out.mu);
        free(copy);
        free(item);
        return;
    }
    if (g_out.tail) {
        g_out.tail->next = item;
    } else {
        g_out.head = item;
    }
    g_out.tail = item;
    pthread_cond_signal(&g_out.cv);
    pthread_mutex_unlock(&g_out.mu);
}

static int out_spawn_locked(const char *path, char *const text, pid_t *pid_out) {
    posix_spawn_file_actions_t actions;
    int has_actions = posix_spawn_file_actions_init(&actions) == 0;
    if (has_actions) {
        (void)posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
        (void)posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    }
    char *const argv[] = { (char *)"wtype", (char *)"--", text, NULL };
    pid_t pid = 0;
    int rc = posix_spawn(&pid, path, has_actions ? &actions : NULL, NULL, argv, environ);
    if (has_actions) {
        posix_spawn_file_actions_destroy(&actions);
    }
    if (rc == 0) {
        *pid_out = pid;
    }
    return rc;
}

static void *out_worker_main(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_out.mu);
        while (!g_out.stop &&
               (g_out.head == NULL || !g_out.enabled || g_out.paused || !g_out.available)) {
            pthread_cond_wait(&g_out.cv, &g_out.mu);
        }
        if (g_out.stop) {
            pthread_mutex_unlock(&g_out.mu);
            break;
        }
        OutItem *item = g_out.head;
        g_out.head = item->next;
        if (!g_out.head) {
            g_out.tail = NULL;
        }
        char path[TASR_PATH_CAP];
        snprintf(path, sizeof path, "%s", g_out.wtype_path);
        unsigned long gen = g_out.gen;
        pid_t pid = 0;
        int rc = out_spawn_locked(path, item->text, &pid);
        if (rc == 0 && pid > 0) {
            g_out.child = pid;
        } else {
            char msg[256];
            snprintf(msg, sizeof msg, "cannot run wtype: %s", strerror(rc));
            out_set_error_locked(msg);
            if (rc == ENOENT || rc == EACCES) {
                g_out.available = 0;
            }
        }
        pthread_mutex_unlock(&g_out.mu);

        free(item->text);
        free(item);
        if (rc != 0 || pid <= 0) {
            continue;
        }

        // Typing time grows with the text length, so wait until wtype exits
        // instead of cutting a long commit short. Pausing, switching language
        // or model, and stopping still terminate the child with SIGTERM.
        int status = 0;
        int reaped = 0;
        for (;;) {
            pid_t got = waitpid(pid, &status, 0);
            if (got == pid) {
                reaped = 1;
                break;
            }
            if (got < 0 && errno == EINTR) {
                continue;
            }
            break;
        }
        if (!reaped) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
        }

        pthread_mutex_lock(&g_out.mu);
        if (g_out.child == pid) {
            g_out.child = 0;
        }
        // A reset or pause killed this child and advanced the generation; ignore
        // its interrupted status so a stale failure never overwrites the UI error.
        if (g_out.gen == gen) {
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                if (strncmp(g_out.error, "wtype failed", 12) == 0) {
                    g_out.error[0] = 0;
                }
            } else if (!WIFSIGNALED(status) ||
                       !(WIFSIGNALED(status) && (WTERMSIG(status) == SIGTERM || WTERMSIG(status) == SIGKILL))) {
                char msg[256];
                snprintf(msg, sizeof msg, "wtype failed (exit %d)",
                         WIFEXITED(status) ? WEXITSTATUS(status) : -1);
                out_set_error_locked(msg);
            }
        }
        pthread_mutex_unlock(&g_out.mu);
    }
    return NULL;
}

static int out_ensure_thread(void) {
    if (g_out_thread_live) {
        return 0;
    }
    pthread_mutex_lock(&g_out.mu);
    g_out.stop = 0;
    pthread_mutex_unlock(&g_out.mu);
    if (pthread_create(&g_out_thread, NULL, out_worker_main, NULL) != 0) {
        pthread_mutex_lock(&g_out.mu);
        out_set_error_locked("cannot start output thread");
        pthread_mutex_unlock(&g_out.mu);
        return -1;
    }
    g_out_thread_live = 1;
    return 0;
}

static void out_stop_thread(void) {
    if (!g_out_thread_live) {
        out_reset_all();
        return;
    }
    pthread_mutex_lock(&g_out.mu);
    g_out.stop = 1;
    pid_t pid = out_reset_locked();
    pthread_cond_broadcast(&g_out.cv);
    pthread_mutex_unlock(&g_out.mu);
    if (pid > 0) {
        kill(pid, SIGTERM);
    }
    pthread_join(g_out_thread, NULL);
    g_out_thread_live = 0;
    pthread_mutex_lock(&g_out.mu);
    g_out.stop = 0;
    pthread_mutex_unlock(&g_out.mu);
}

// ------------------------------------------------------------ levels --------

static int update_levels(const float *pcm, size_t n) {
    static float noise_floor = 0.012f;
    static int tables_ready = 0;
    static float hann[TASR_CHUNK_SAMPLES];
    static float coeff[TASR_BARS];
    if (!tables_ready) {
        for (size_t i = 0; i < TASR_CHUNK_SAMPLES; i++) {
            float denom = (float)(TASR_CHUNK_SAMPLES > 1 ? TASR_CHUNK_SAMPLES - 1 : 1);
            hann[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * (float)i / denom);
        }
        for (int b = 0; b < TASR_BARS; b++) {
            float frac = (float)b / (float)(TASR_BARS - 1);
            float freq = 90.0f * powf(9000.0f / 90.0f, frac);
            float w = 2.0f * (float)M_PI * freq / 16000.0f;
            coeff[b] = 2.0f * cosf(w);
        }
        tables_ready = 1;
    }
    float sum = 0.0f;
    float sum_sq = 0.0f;
    for (size_t i = 0; i < n; i++) {
        float v = pcm[i];
        sum += v;
        sum_sq += v * v;
    }
    float mean = sum / (float)(n > 0 ? n : 1);
    float var = sum_sq / (float)(n > 0 ? n : 1) - mean * mean;
    if (var < 0.0f) var = 0.0f;
    float rms = sqrtf(var);
    if (!isfinite(rms) || rms < 0.0f) {
        rms = 0.0f;
    }
    if (rms < noise_floor) {
        noise_floor = noise_floor * 0.85f + rms * 0.15f;
    } else {
        noise_floor = noise_floor * 0.998f + rms * 0.002f;
    }
    if (noise_floor < 0.0005f) noise_floor = 0.0005f;
    if (noise_floor > 0.25f) noise_floor = 0.25f;

    float raw = (rms - noise_floor * 1.7f) * 9.0f;
    if (raw < 0.0f) raw = 0.0f;
    if (raw > 1.0f) raw = 1.0f;

    float fresh[TASR_BARS];
    int use_tables = n == TASR_CHUNK_SAMPLES;
    for (int b = 0; b < TASR_BARS; b++) {
        float c = coeff[b];
        float s1 = 0.0f, s2 = 0.0f;
        for (size_t i = 0; i < n; i++) {
            float win = use_tables
                ? hann[i]
                : 0.5f - 0.5f * cosf(2.0f * (float)M_PI * (float)i / (float)(n > 1 ? n - 1 : 1));
            float s0 = (pcm[i] - mean) * win + c * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        float mag = sqrtf(s1 * s1 + s2 * s2 - c * s1 * s2);
        float amp = mag * 4.0f / (float)(n > 0 ? n : 1);
        if (!isfinite(amp) || amp < 0.0f) amp = 0.0f;
        float v = amp * 14.0f - noise_floor * 8.0f;
        if (v < 0.0f) v = 0.0f;
        if (v > 1.0f) v = 1.0f;
        if (v <= 0.30f) {
            v = 0.0f;
        } else {
            v = (v - 0.30f) / 0.70f;
        }
        fresh[b] = v;
    }

    pthread_mutex_lock(&g.mu);
    float old = g.level;
    g.level = raw > old ? old * 0.35f + raw * 0.65f : old * 0.82f + raw * 0.18f;
    if (g.level < 0.0f) g.level = 0.0f;
    for (int b = 0; b < TASR_BARS; b++) {
        float prev = g.bars[b];
        float v = fresh[b];
        if (v > prev) {
            g.bars[b] = v;
        } else {
            g.bars[b] = prev * 0.80f + v * 0.20f;
        }
    }
    if (raw > 0.09f) {
        g.speak_hold = 14;
    } else if (g.speak_hold > 0) {
        g.speak_hold--;
    }
    g.speaking = g.speak_hold > 0;
    pthread_mutex_unlock(&g.mu);
    return raw > 0.09f;
}

// --------------------------------------------------------- JSON events ------

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    int count;
} WB;

static void wb_init(WB *w, char *buf, size_t cap) {
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->count = 0;
    if (cap > 0) {
        buf[0] = 0;
    }
}

static void wb_add(WB *w, const char *text, int join) {
    if (w->count > 0 && !join) {
        if (w->len + 1 < w->cap) {
            w->buf[w->len++] = ' ';
        }
    }
    for (const char *s = text ? text : ""; *s; s++) {
        if (w->len + 1 < w->cap) {
            w->buf[w->len++] = *s;
        }
    }
    if (w->cap > 0) {
        w->buf[w->len] = 0;
    }
    w->count++;
}

static void parse_words_json(json_object *arr, WB *wb) {
    if (!arr || !json_object_is_type(arr, json_type_array)) {
        return;
    }
    size_t n = json_object_array_length(arr);
    for (size_t i = 0; i < n; i++) {
        json_object *w = json_object_array_get_idx(arr, i);
        if (!w || !json_object_is_type(w, json_type_object)) {
            continue;
        }
        json_object *text = NULL;
        if (!json_object_object_get_ex(w, "text", &text) || !text ||
            !json_object_is_type(text, json_type_string)) {
            continue;
        }
        json_object *join = NULL;
        int join_flag = 0;
        if (json_object_object_get_ex(w, "join", &join) && join &&
            json_object_is_type(join, json_type_boolean)) {
            join_flag = json_object_get_boolean(join) ? 1 : 0;
        }
        const char *ts = json_object_get_string(text);
        wb_add(wb, ts ? ts : "", join_flag);
    }
}

static void append_committed(const char *text, size_t len) {
    size_t appended = 0;
    pthread_mutex_lock(&g.mu);
    if (len > 0) {
        int need_space = g.committed_len > 0 && g.committed[g.committed_len - 1] != ' ' &&
                         g.committed[g.committed_len - 1] != '\n';
        size_t need = len + (need_space ? 1u : 0u);
        if (need + 1 > sizeof g.committed) {
            size_t drop = need + 1 - sizeof g.committed;
            if (drop > g.committed_len) {
                drop = g.committed_len;
            }
            while (drop < g.committed_len && ((unsigned char)g.committed[drop] & 0xC0u) == 0x80u) {
                drop++;
            }
            if (drop > 0) {
                size_t sp = drop;
                while (sp < g.committed_len && g.committed[sp] != ' ' && g.committed[sp] != '\n') {
                    sp++;
                }
                if (sp < g.committed_len) {
                    drop = sp + 1;
                }
            }
            memmove(g.committed, g.committed + drop, g.committed_len - drop);
            g.committed_len -= drop;
            g.committed[g.committed_len] = 0;
        }
        if (need_space && g.committed_len + 1 < sizeof g.committed) {
            g.committed[g.committed_len++] = ' ';
        }
        size_t room = sizeof g.committed - 1 - g.committed_len;
        if (len > room) {
            len = room;
        }
        memcpy(g.committed + g.committed_len, text, len);
        g.committed_len += len;
        appended = len;
        g.committed[g.committed_len] = 0;
    }
    g.partial[0] = 0;
    g.rev++;
    pthread_mutex_unlock(&g.mu);
    if (appended > 0) {
        out_enqueue_commit(text, appended);
    }
}

static void replace_committed(const char *text, size_t len) {
    pthread_mutex_lock(&g.mu);
    if (len >= sizeof g.committed) {
        len = sizeof g.committed - 1;
    }
    memcpy(g.committed, text, len);
    g.committed_len = len;
    g.committed[g.committed_len] = 0;
    g.partial[0] = 0;
    g.rev++;
    pthread_mutex_unlock(&g.mu);
}

static void replace_partial(const char *text, size_t len) {
    pthread_mutex_lock(&g.mu);
    if (len >= sizeof g.partial) {
        len = sizeof g.partial - 1;
    }
    memcpy(g.partial, text, len);
    g.partial[len] = 0;
    g.rev++;
    pthread_mutex_unlock(&g.mu);
}

static void parse_event_json(json_object *obj) {
    if (!obj || !json_object_is_type(obj, json_type_object)) {
        return;
    }
    json_object *type_obj = NULL;
    const char *type = "";
    if (json_object_object_get_ex(obj, "type", &type_obj) && type_obj &&
        json_object_is_type(type_obj, json_type_string)) {
        type = json_object_get_string(type_obj);
    }

    char words[TASR_COMMIT_CAP / 2];
    char partial[TASR_PARTIAL_CAP];
    WB wb_words;
    WB wb_partial;
    wb_init(&wb_words, words, sizeof words);
    wb_init(&wb_partial, partial, sizeof partial);

    json_object *arr = NULL;
    if (json_object_object_get_ex(obj, "words", &arr)) {
        parse_words_json(arr, &wb_words);
    }
    if (json_object_object_get_ex(obj, "open", &arr)) {
        parse_words_json(arr, &wb_partial);
    }
    if (json_object_object_get_ex(obj, "tail", &arr)) {
        parse_words_json(arr, &wb_partial);
    }

    if (strcmp(type, "commit") == 0) {
        append_committed(wb_words.buf, wb_words.len);
    } else if (strcmp(type, "replace") == 0) {
        replace_committed(wb_words.buf, wb_words.len);
    } else if (strcmp(type, "partial") == 0) {
        replace_partial(wb_partial.buf, wb_partial.len);
    } else if (strcmp(type, "eou") == 0) {
        float pval = 0.0f;
        json_object *p_obj = NULL;
        if (json_object_object_get_ex(obj, "p", &p_obj) && p_obj) {
            pval = (float)json_object_get_double(p_obj);
        } else if (json_object_object_get_ex(obj, "at", &p_obj) && p_obj) {
            pval = (float)json_object_get_double(p_obj);
        }
        pthread_mutex_lock(&g.mu);
        g.eou = pval;
        pthread_mutex_unlock(&g.mu);
    }
}

static void parse_events(const char *json) {
    if (!json || !*json) {
        return;
    }
    json_tokener *tok = json_tokener_new();
    if (!tok) {
        return;
    }
    enum json_tokener_error jerr = json_tokener_success;
    json_object *root = json_tokener_parse_ex(tok, json, (int)strlen(json));
    jerr = json_tokener_get_error(tok);
    json_tokener_free(tok);
    if (jerr != json_tokener_success || !root) {
        if (root) {
            json_object_put(root);
        }
        return;
    }
    if (json_object_is_type(root, json_type_array)) {
        size_t n = json_object_array_length(root);
        for (size_t i = 0; i < n; i++) {
            json_object *item = json_object_array_get_idx(root, i);
            parse_event_json(item);
        }
    } else if (json_object_is_type(root, json_type_object)) {
        parse_event_json(root);
    }
    json_object_put(root);
}

// --------------------------------------------------------- model store ------
// Models live only under ~/.config/tinyasr-blood/models (or $XDG_CONFIG_HOME).
// Missing default models and packs chosen from the model menu are downloaded
// from Hugging Face into a temporary part file and renamed into place only when
// complete.

#define TASR_CATALOG_LOADING 1
#define TASR_CATALOG_READY 2
#define TASR_CATALOG_ERROR 3
#define TASR_DL_RUNNING 1
#define TASR_DL_DONE 2
#define TASR_DL_ERROR 3
#define TASR_DL_CANCELED 4

typedef struct {
    char name[TASR_NAME_CAP];
    uint64_t size;
} CatalogEntry;

typedef struct {
    pthread_mutex_t mu;
    CatalogEntry entries[TASR_CATALOG_MAX];
    int count;
    int catalog_state;
    char catalog_error[256];
    int dl_state;
    char dl_name[TASR_NAME_CAP];
    uint64_t dl_done;
    uint64_t dl_total;
    char dl_error[256];
    atomic_int dl_cancel;
} ModelState;

static ModelState g_ms = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .count = 0,
    .catalog_state = 0,
    .catalog_error = "",
    .dl_state = 0,
    .dl_name = "",
    .dl_done = 0,
    .dl_total = 0,
    .dl_error = "",
    .dl_cancel = 0,
};

static char g_ret_model_name[TASR_NAME_CAP];
static char g_ret_model_error[320];
static char g_ret_model_dir[TASR_PATH_CAP];
static char g_ret_dl_name[TASR_NAME_CAP];

static void config_dir_path(char *out, size_t cap) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) {
        snprintf(out, cap, "%s/tinyasr-blood", xdg);
        return;
    }
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(out, cap, "%s/.config/tinyasr-blood", home);
        return;
    }
    snprintf(out, cap, ".tinyasr-blood");
}

static void models_dir_path(char *out, size_t cap) {
    char base[TASR_PATH_CAP];
    config_dir_path(base, sizeof base);
    snprintf(out, cap, "%s/models", base);
}

static int mkdir_p(const char *path) {
    char tmp[TASR_PATH_CAP];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof tmp) {
        return 0;
    }
    memcpy(tmp, path, len + 1);
    if (tmp[len - 1] == '/') {
        tmp[len - 1] = 0;
    }
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, 0700) != 0 && errno != EEXIST) {
                *p = '/';
                return 0;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST) {
        return 0;
    }
    return 1;
}

static int is_safe_model_name(const char *name) {
    if (!name || !*name || name[0] == '.') {
        return 0;
    }
    for (const char *p = name; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '-' || c == '_' || c == '.')) {
            return 0;
        }
    }
    return strstr(name, "..") == NULL;
}

static void base_name_of(const char *path, char *out, size_t cap) {
    const char *slash = path ? strrchr(path, '/') : NULL;
    const char *base = slash ? slash + 1 : (path ? path : "");
    snprintf(out, cap, "%s", base);
}

static int ends_with(const char *s, const char *suffix) {
    size_t a = strlen(s);
    size_t b = strlen(suffix);
    return a >= b && strcmp(s + a - b, suffix) == 0;
}

static pthread_once_t g_curl_once = PTHREAD_ONCE_INIT;
static void curl_init_once(void) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} MemBuf;

static size_t mem_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    MemBuf *mb = (MemBuf *)userdata;
    size_t bytes = size * nmemb;
    if (mb->len + bytes + 1 > mb->cap) {
        size_t next = mb->cap ? mb->cap : 16384u;
        while (next < mb->len + bytes + 1) {
            next *= 2u;
        }
        char *nb = (char *)realloc(mb->data, next);
        if (!nb) {
            return 0;
        }
        mb->data = nb;
        mb->cap = next;
    }
    memcpy(mb->data + mb->len, ptr, bytes);
    mb->len += bytes;
    mb->data[mb->len] = 0;
    return bytes;
}

static size_t file_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    FILE *fp = (FILE *)userdata;
    size_t bytes = size * nmemb;
    return fwrite(ptr, 1, bytes, fp);
}

static int curl_download_sync(const char *name, const char *dest) {
    pthread_once(&g_curl_once, curl_init_once);
    char url[TASR_PATH_CAP + 256];
    snprintf(url, sizeof url, "%s%s", TASR_DOWNLOAD_BASE, name);
    char tmp[TASR_PATH_CAP];
    snprintf(tmp, sizeof tmp, "%s.part.%ld", dest, (long)getpid());
    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        return 0;
    }
    CURL *c = curl_easy_init();
    if (!c) {
        fclose(fp);
        unlink(tmp);
        return 0;
    }
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, file_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, fp);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "tinyasr-blood/0.1");
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (fflush(fp) != 0 || fsync(fileno(fp)) != 0) {
        rc = CURLE_WRITE_ERROR;
    }
    fclose(fp);
    if (rc != CURLE_OK || code < 200 || code >= 300) {
        unlink(tmp);
        return 0;
    }
    if (rename(tmp, dest) != 0) {
        unlink(tmp);
        return 0;
    }
    return 1;
}

static int ensure_model_file(const char *name, int required) {
    if (!is_safe_model_name(name)) {
        if (required) {
            char msg[256];
            snprintf(msg, sizeof msg, "invalid model name: %s", name ? name : "");
            set_error_status("ERROR", msg);
        }
        return 0;
    }
    char dir[TASR_PATH_CAP];
    char target[TASR_PATH_CAP];
    models_dir_path(dir, sizeof dir);
    if (!mkdir_p(dir)) {
        if (required) {
            set_error_status("ERROR", "cannot create models directory");
        }
        return 0;
    }
    snprintf(target, sizeof target, "%s/%s", dir, name);
    struct stat st;
    if (stat(target, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
        return 1;
    }
    if (curl_download_sync(name, target)) {
        return 1;
    }
    if (required) {
        char msg[512];
        snprintf(msg, sizeof msg, "cannot download or find %s", name);
        set_error_status("ERROR", msg);
    }
    return 0;
}

static int catalog_entry_cmp(const void *a, const void *b) {
    const CatalogEntry *ea = (const CatalogEntry *)a;
    const CatalogEntry *eb = (const CatalogEntry *)b;
    return strcmp(ea->name, eb->name);
}

static void *catalog_thread_main(void *arg) {
    (void)arg;
    pthread_once(&g_curl_once, curl_init_once);
    MemBuf mb = { NULL, 0, 0 };
    CURL *c = curl_easy_init();
    CURLcode rc = CURLE_FAILED_INIT;
    long code = 0;
    if (c) {
        curl_easy_setopt(c, CURLOPT_URL, TASR_CATALOG_URL);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, mem_write_cb);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, &mb);
        curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
        curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 512L);
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 20L);
        curl_easy_setopt(c, CURLOPT_USERAGENT, "tinyasr-blood/0.1");
        rc = curl_easy_perform(c);
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        curl_easy_cleanup(c);
    }
    if (rc != CURLE_OK || code < 200 || code >= 300 || !mb.data) {
        char err[256];
        snprintf(err, sizeof err, "catalog: %s", rc != CURLE_OK ? curl_easy_strerror(rc) : "HTTP error");
        free(mb.data);
        pthread_mutex_lock(&g_ms.mu);
        snprintf(g_ms.catalog_error, sizeof g_ms.catalog_error, "%s", err);
        g_ms.catalog_state = TASR_CATALOG_ERROR;
        pthread_mutex_unlock(&g_ms.mu);
        return NULL;
    }
    json_object *root = json_tokener_parse(mb.data);
    free(mb.data);
    if (!root || !json_object_is_type(root, json_type_array)) {
        if (root) {
            json_object_put(root);
        }
        pthread_mutex_lock(&g_ms.mu);
        snprintf(g_ms.catalog_error, sizeof g_ms.catalog_error, "catalog: invalid response");
        g_ms.catalog_state = TASR_CATALOG_ERROR;
        pthread_mutex_unlock(&g_ms.mu);
        return NULL;
    }
    CatalogEntry found[TASR_CATALOG_MAX];
    int count = 0;
    size_t n = json_object_array_length(root);
    for (size_t i = 0; i < n && count < TASR_CATALOG_MAX; i++) {
        json_object *item = json_object_array_get_idx(root, i);
        if (!item || !json_object_is_type(item, json_type_object)) {
            continue;
        }
        json_object *path_obj = NULL;
        json_object *size_obj = NULL;
        if (!json_object_object_get_ex(item, "path", &path_obj) || !path_obj ||
            !json_object_is_type(path_obj, json_type_string)) {
            continue;
        }
        const char *path = json_object_get_string(path_obj);
        if (!path || strncmp(path, "models/", 7) != 0) {
            continue;
        }
        const char *base = path + 7;
        if (!ends_with(base, ".tzf.gz") || !is_safe_model_name(base)) {
            continue;
        }
        uint64_t size = 0;
        if (json_object_object_get_ex(item, "size", &size_obj) && size_obj) {
            int64_t v = json_object_get_int64(size_obj);
            if (v > 0) {
                size = (uint64_t)v;
            }
        }
        snprintf(found[count].name, sizeof found[count].name, "%s", base);
        found[count].size = size;
        count++;
    }
    json_object_put(root);
    qsort(found, (size_t)count, sizeof found[0], catalog_entry_cmp);
    pthread_mutex_lock(&g_ms.mu);
    g_ms.count = count;
    memcpy(g_ms.entries, found, (size_t)count * sizeof found[0]);
    g_ms.catalog_error[0] = 0;
    g_ms.catalog_state = TASR_CATALOG_READY;
    pthread_mutex_unlock(&g_ms.mu);
    return NULL;
}

typedef struct {
    char name[TASR_NAME_CAP];
    char dest[TASR_PATH_CAP];
    char part[TASR_PATH_CAP];
} DownloadJob;

static size_t dl_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    FILE *fp = (FILE *)userdata;
    size_t bytes = size * nmemb;
    if (atomic_load(&g_ms.dl_cancel)) {
        return 0;
    }
    if (fwrite(ptr, 1, bytes, fp) != bytes) {
        return 0;
    }
    pthread_mutex_lock(&g_ms.mu);
    g_ms.dl_done += bytes;
    if (g_ms.dl_total == 0) {
        g_ms.dl_total = g_ms.dl_done;
    }
    pthread_mutex_unlock(&g_ms.mu);
    return bytes;
}

static int dl_xfer_cb(void *userdata, curl_off_t dltotal, curl_off_t dlnow,
                      curl_off_t ultotal, curl_off_t ulnow) {
    (void)userdata;
    (void)ultotal;
    (void)ulnow;
    if (atomic_load(&g_ms.dl_cancel)) {
        return 1;
    }
    pthread_mutex_lock(&g_ms.mu);
    if (dltotal > 0) {
        g_ms.dl_total = (uint64_t)dltotal;
    }
    if (dlnow > 0) {
        g_ms.dl_done = (uint64_t)dlnow;
    }
    pthread_mutex_unlock(&g_ms.mu);
    return 0;
}

static void *download_thread_main(void *arg) {
    DownloadJob *job = (DownloadJob *)arg;
    pthread_once(&g_curl_once, curl_init_once);
    char url[TASR_PATH_CAP + 256];
    snprintf(url, sizeof url, "%s%s", TASR_DOWNLOAD_BASE, job->name);
    FILE *fp = fopen(job->part, "wb");
    CURL *c = NULL;
    CURLcode rc = CURLE_FAILED_INIT;
    long code = 0;
    if (fp) {
        c = curl_easy_init();
    }
    if (fp && c) {
        curl_easy_setopt(c, CURLOPT_URL, url);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, dl_write_cb);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, fp);
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, dl_xfer_cb);
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
        curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 512L);
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
        curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(c, CURLOPT_USERAGENT, "tinyasr-blood/0.1");
        rc = curl_easy_perform(c);
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        curl_easy_cleanup(c);
    }
    if (fp) {
        if (fflush(fp) != 0 || fsync(fileno(fp)) != 0) {
            rc = CURLE_WRITE_ERROR;
        }
        fclose(fp);
    }
    int canceled = atomic_load(&g_ms.dl_cancel);
    char err[256] = "";
    int state = TASR_DL_DONE;
    uint64_t final_size = 0;
    if (canceled) {
        state = TASR_DL_CANCELED;
        snprintf(err, sizeof err, "download canceled");
        unlink(job->part);
    } else if (rc != CURLE_OK || code < 200 || code >= 300) {
        state = TASR_DL_ERROR;
        snprintf(err, sizeof err, "download failed: %s",
                 rc != CURLE_OK ? curl_easy_strerror(rc) : "HTTP error");
        unlink(job->part);
    } else if (rename(job->part, job->dest) != 0) {
        state = TASR_DL_ERROR;
        snprintf(err, sizeof err, "cannot save downloaded model");
        unlink(job->part);
    } else {
        struct stat st;
        if (stat(job->dest, &st) == 0) {
            final_size = (uint64_t)st.st_size;
        }
    }
    pthread_mutex_lock(&g_ms.mu);
    g_ms.dl_state = state;
    if (state == TASR_DL_DONE) {
        g_ms.dl_done = final_size;
        g_ms.dl_total = final_size;
        g_ms.dl_error[0] = 0;
    } else {
        snprintf(g_ms.dl_error, sizeof g_ms.dl_error, "%s", err);
    }
    pthread_mutex_unlock(&g_ms.mu);
    free(job);
    return NULL;
}

int tasr_models_catalog_state(void) {
    pthread_mutex_lock(&g_ms.mu);
    int v = g_ms.catalog_state;
    pthread_mutex_unlock(&g_ms.mu);
    return v;
}

int tasr_models_catalog_refresh(void) {
    pthread_mutex_lock(&g_ms.mu);
    if (g_ms.catalog_state == TASR_CATALOG_LOADING) {
        pthread_mutex_unlock(&g_ms.mu);
        return 0;
    }
    g_ms.catalog_state = TASR_CATALOG_LOADING;
    g_ms.catalog_error[0] = 0;
    pthread_mutex_unlock(&g_ms.mu);
    pthread_t th;
    if (pthread_create(&th, NULL, catalog_thread_main, NULL) != 0) {
        pthread_mutex_lock(&g_ms.mu);
        g_ms.catalog_state = TASR_CATALOG_ERROR;
        snprintf(g_ms.catalog_error, sizeof g_ms.catalog_error, "cannot start catalog thread");
        pthread_mutex_unlock(&g_ms.mu);
        return -1;
    }
    pthread_detach(th);
    return 0;
}

const char *tasr_models_catalog_error(void) {
    pthread_mutex_lock(&g_ms.mu);
    snprintf(g_ret_model_error, sizeof g_ret_model_error, "%s", g_ms.catalog_error);
    pthread_mutex_unlock(&g_ms.mu);
    return g_ret_model_error;
}

int tasr_models_count(void) {
    pthread_mutex_lock(&g_ms.mu);
    int n = g_ms.count;
    pthread_mutex_unlock(&g_ms.mu);
    return n;
}

const char *tasr_models_name(uint32_t i) {
    pthread_mutex_lock(&g_ms.mu);
    if (i < (uint32_t)g_ms.count) {
        snprintf(g_ret_model_name, sizeof g_ret_model_name, "%s", g_ms.entries[i].name);
    } else {
        g_ret_model_name[0] = 0;
    }
    pthread_mutex_unlock(&g_ms.mu);
    return g_ret_model_name;
}

uint64_t tasr_models_size(uint32_t i) {
    pthread_mutex_lock(&g_ms.mu);
    uint64_t v = 0;
    if (i < (uint32_t)g_ms.count) {
        v = g_ms.entries[i].size;
    }
    pthread_mutex_unlock(&g_ms.mu);
    return v;
}

int tasr_models_installed(const char *name) {
    if (!is_safe_model_name(name)) {
        return 0;
    }
    char dir[TASR_PATH_CAP];
    char path[TASR_PATH_CAP];
    models_dir_path(dir, sizeof dir);
    snprintf(path, sizeof path, "%s/%s", dir, name);
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 ? 1 : 0;
}

int tasr_models_download_start(const char *name) {
    if (!is_safe_model_name(name) || !ends_with(name, ".gz")) {
        return -1;
    }
    char dir[TASR_PATH_CAP];
    char dest[TASR_PATH_CAP];
    models_dir_path(dir, sizeof dir);
    if (!mkdir_p(dir)) {
        return -1;
    }
    snprintf(dest, sizeof dest, "%s/%s", dir, name);
    struct stat st;
    if (stat(dest, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
        pthread_mutex_lock(&g_ms.mu);
        g_ms.dl_state = TASR_DL_DONE;
        snprintf(g_ms.dl_name, sizeof g_ms.dl_name, "%s", name);
        g_ms.dl_done = (uint64_t)st.st_size;
        g_ms.dl_total = g_ms.dl_done;
        g_ms.dl_error[0] = 0;
        pthread_mutex_unlock(&g_ms.mu);
        return 0;
    }
    pthread_mutex_lock(&g_ms.mu);
    if (g_ms.dl_state == TASR_DL_RUNNING) {
        pthread_mutex_unlock(&g_ms.mu);
        return -1;
    }
    g_ms.dl_state = TASR_DL_RUNNING;
    snprintf(g_ms.dl_name, sizeof g_ms.dl_name, "%s", name);
    g_ms.dl_done = 0;
    g_ms.dl_total = 0;
    g_ms.dl_error[0] = 0;
    atomic_store(&g_ms.dl_cancel, 0);
    pthread_mutex_unlock(&g_ms.mu);

    DownloadJob *job = (DownloadJob *)calloc(1, sizeof *job);
    if (!job) {
        pthread_mutex_lock(&g_ms.mu);
        g_ms.dl_state = TASR_DL_ERROR;
        snprintf(g_ms.dl_error, sizeof g_ms.dl_error, "out of memory");
        pthread_mutex_unlock(&g_ms.mu);
        return -1;
    }
    snprintf(job->name, sizeof job->name, "%s", name);
    snprintf(job->dest, sizeof job->dest, "%s", dest);
    snprintf(job->part, sizeof job->part, "%s/.download-%ld.part", dir, (long)getpid());
    pthread_t th;
    if (pthread_create(&th, NULL, download_thread_main, job) != 0) {
        free(job);
        pthread_mutex_lock(&g_ms.mu);
        g_ms.dl_state = TASR_DL_ERROR;
        snprintf(g_ms.dl_error, sizeof g_ms.dl_error, "cannot start download thread");
        pthread_mutex_unlock(&g_ms.mu);
        return -1;
    }
    pthread_detach(th);
    return 0;
}

void tasr_models_download_cancel(void) {
    atomic_store(&g_ms.dl_cancel, 1);
}

int tasr_models_download_state(void) {
    pthread_mutex_lock(&g_ms.mu);
    int v = g_ms.dl_state;
    pthread_mutex_unlock(&g_ms.mu);
    return v;
}

const char *tasr_models_download_name(void) {
    pthread_mutex_lock(&g_ms.mu);
    snprintf(g_ret_dl_name, sizeof g_ret_dl_name, "%s", g_ms.dl_name);
    pthread_mutex_unlock(&g_ms.mu);
    return g_ret_dl_name;
}

uint64_t tasr_models_download_done(void) {
    pthread_mutex_lock(&g_ms.mu);
    uint64_t v = g_ms.dl_done;
    pthread_mutex_unlock(&g_ms.mu);
    return v;
}

uint64_t tasr_models_download_total(void) {
    pthread_mutex_lock(&g_ms.mu);
    uint64_t v = g_ms.dl_total;
    pthread_mutex_unlock(&g_ms.mu);
    return v;
}

const char *tasr_models_download_error(void) {
    pthread_mutex_lock(&g_ms.mu);
    snprintf(g_ret_model_error, sizeof g_ret_model_error, "%s", g_ms.dl_error);
    pthread_mutex_unlock(&g_ms.mu);
    return g_ret_model_error;
}

const char *tasr_models_dir(void) {
    char dir[TASR_PATH_CAP];
    models_dir_path(dir, sizeof dir);
    snprintf(g_ret_model_dir, sizeof g_ret_model_dir, "%s", dir);
    return g_ret_model_dir;
}

// ----------------------------------------------------------- model load -----

static int decompress_gz_to_temp(const char *path, char *out, size_t cap) {
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir) {
        tmpdir = "/tmp";
    }
    char tmpl[TASR_PATH_CAP];
    snprintf(tmpl, sizeof tmpl, "%s/tinyasr-blood-XXXXXX", tmpdir);
    int fd = mkstemp(tmpl);
    if (fd < 0) {
        return 0;
    }
    gzFile f = gzopen(path, "rb");
    if (!f) {
        close(fd);
        unlink(tmpl);
        return 0;
    }
    char buf[65536];
    int ok = 1;
    for (;;) {
        int n = gzread(f, buf, (unsigned)sizeof buf);
        if (n < 0) {
            ok = 0;
            break;
        }
        if (n == 0) {
            if (!gzeof(f)) {
                ok = 0;
            }
            break;
        }
        int off = 0;
        while (off < n) {
            ssize_t w = write(fd, buf + off, (size_t)(n - off));
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                ok = 0;
                break;
            }
            off += (int)w;
        }
        if (!ok) {
            break;
        }
    }
    if (gzclose(f) != Z_OK) {
        ok = 0;
    }
    if (close(fd) != 0) {
        ok = 0;
    }
    if (!ok) {
        unlink(tmpl);
        return 0;
    }
    snprintf(out, cap, "%s", tmpl);
    return 1;
}

static int resolve_or_seed(const char *in, int required, char *out, size_t cap) {
    if (!in || !*in) {
        if (required) {
            set_error_status("ERROR", "model path is empty");
        }
        return 0;
    }
    char name[TASR_NAME_CAP];
    base_name_of(in, name, sizeof name);
    if (!ensure_model_file(name, required)) {
        return 0;
    }
    char dir[TASR_PATH_CAP];
    models_dir_path(dir, sizeof dir);
    snprintf(out, cap, "%s/%s", dir, name);
    if (access(out, R_OK) != 0) {
        if (required) {
            char msg[600];
            snprintf(msg, sizeof msg, "cannot read %s", name);
            set_error_status("ERROR", msg);
        }
        return 0;
    }
    return 1;
}

static int load_gz(const char *path, unsigned char **out, size_t *out_len) {
    gzFile f = gzopen(path, "rb");
    if (!f) {
        return 0;
    }
    size_t cap = 1u << 20;
    size_t len = 0;
    unsigned char *buf = (unsigned char *)malloc(cap);
    if (!buf) {
        gzclose(f);
        return 0;
    }
    for (;;) {
        if (len == cap) {
            if (cap > (1u << 28)) {
                free(buf);
                gzclose(f);
                return 0;
            }
            cap *= 2;
            unsigned char *nb = (unsigned char *)realloc(buf, cap);
            if (!nb) {
                free(buf);
                gzclose(f);
                return 0;
            }
            buf = nb;
        }
        int n = gzread(f, buf + len, (unsigned)(cap - len));
        if (n < 0) {
            free(buf);
            gzclose(f);
            return 0;
        }
        if (n == 0) {
            if (!gzeof(f)) {
                free(buf);
                gzclose(f);
                return 0;
            }
            break;
        }
        len += (size_t)n;
    }
    gzclose(f);
    *out = buf;
    *out_len = len;
    return 1;
}

static int load_models_from_disk(void) {
    char asr_path[TASR_PATH_CAP];
    char vad_path[TASR_PATH_CAP];
    if (!resolve_or_seed(g_asr_path, 1, asr_path, sizeof asr_path)) {
        return 0;
    }
    if (!resolve_or_seed(g_vad_path, 1, vad_path, sizeof vad_path)) {
        return 0;
    }

    char asr_tmp[TASR_PATH_CAP];
    char vad_tmp[TASR_PATH_CAP];
    if (!decompress_gz_to_temp(asr_path, asr_tmp, sizeof asr_tmp)) {
        char msg[600];
        snprintf(msg, sizeof msg, "cannot read %s", asr_path);
        set_error_status("ERROR", msg);
        return 0;
    }
    if (!decompress_gz_to_temp(vad_path, vad_tmp, sizeof vad_tmp)) {
        unlink(asr_tmp);
        char msg[600];
        snprintf(msg, sizeof msg, "cannot read %s", vad_path);
        set_error_status("ERROR", msg);
        return 0;
    }

    char err[512] = "";
    tinyasr_models *m = tinyasr_load_file(asr_tmp, vad_tmp, err, sizeof err);
    unlink(asr_tmp);
    unlink(vad_tmp);
    if (!m) {
        set_error_status("ERROR", err[0] ? err : "model load failed");
        return 0;
    }

    tinyasr_set_threads(m, 4);
    char para_gz[TASR_PATH_CAP];
    char mdir[TASR_PATH_CAP];
    models_dir_path(mdir, sizeof mdir);
    snprintf(para_gz, sizeof para_gz, "%s/%s", mdir, TASR_PARA_NAME);
    if (access(para_gz, R_OK) == 0) {
        char para_tmp[TASR_PATH_CAP];
        if (decompress_gz_to_temp(para_gz, para_tmp, sizeof para_tmp)) {
            char perr[256] = "";
            (void)tinyasr_set_para_file(m, para_tmp, perr, sizeof perr);
            unlink(para_tmp);
        }
    }
    g_models = m;
    snprintf(g_loaded_asr, sizeof g_loaded_asr, "%s", g_asr_path);

    uint32_t count = tinyasr_lang_count(m);
    if (count > TASR_LANG_MAX) {
        count = TASR_LANG_MAX;
    }
    pthread_mutex_lock(&g.mu);
    g.lang_count = (int)count;
    for (uint32_t i = 0; i < count; i++) {
        const char *code = tinyasr_lang(m, i);
        snprintf(g.langs[i], sizeof g.langs[i], "%s", code ? code : "");
    }
    g.meta_rev++;
    pthread_mutex_unlock(&g.mu);
    return 1;
}

static int load_lid_from_disk(void) {
    if (g_lid) {
        return 1;
    }
    char lid_path[TASR_PATH_CAP];
    char vad_path[TASR_PATH_CAP];
    if (!resolve_or_seed(g_lid_path, 1, lid_path, sizeof lid_path)) {
        return 0;
    }
    if (!resolve_or_seed(g_vad_path, 1, vad_path, sizeof vad_path)) {
        return 0;
    }

    unsigned char *lid_data = NULL;
    unsigned char *vad_data = NULL;
    size_t lid_len = 0;
    size_t vad_len = 0;
    if (!load_gz(lid_path, &lid_data, &lid_len)) {
        char msg[600];
        snprintf(msg, sizeof msg, "cannot read %s", lid_path);
        set_error_status("ERROR", msg);
        return 0;
    }
    if (!load_gz(vad_path, &vad_data, &vad_len)) {
        free(lid_data);
        char msg[600];
        snprintf(msg, sizeof msg, "cannot read %s", vad_path);
        set_error_status("ERROR", msg);
        return 0;
    }
    TinylidModel *lid = tinylid_load(lid_data, lid_len);
    free(lid_data);
    if (!lid) {
        free(vad_data);
        set_error_status("ERROR", "language model load failed");
        return 0;
    }
    if (tinylid_set_vad(lid, vad_data, vad_len) != 0) {
        tinylid_free(lid);
        free(vad_data);
        set_error_status("ERROR", "language model VAD failed");
        return 0;
    }
    free(vad_data);
    tinylid_set_threads(lid, 4);
    g_lid = lid;
    return 1;
}


static int is_auto_lang(const char *lang) {
    return lang && strcasecmp(lang, "auto") == 0;
}

static int float_buf_append(float **buf, size_t *len, size_t *cap, const float *src, size_t n) {
    if (n == 0) {
        return 1;
    }
    if (*len + n > TASR_AUTO_BUF_MAX_SAMPLES) {
        if (n >= TASR_AUTO_BUF_MAX_SAMPLES) {
            memcpy(*buf, src + (n - TASR_AUTO_BUF_MAX_SAMPLES), TASR_AUTO_BUF_MAX_SAMPLES * sizeof(float));
            *len = TASR_AUTO_BUF_MAX_SAMPLES;
            return 1;
        }
        size_t drop = *len + n - TASR_AUTO_BUF_MAX_SAMPLES;
        if (drop > *len) {
            drop = *len;
        }
        memmove(*buf, *buf + drop, (*len - drop) * sizeof(float));
        *len -= drop;
    }
    if (*len + n > *cap) {
        size_t next = *cap ? *cap : (16u * 1024u);
        while (next < *len + n) {
            next *= 2u;
        }
        if (next > TASR_AUTO_BUF_MAX_SAMPLES) {
            next = TASR_AUTO_BUF_MAX_SAMPLES;
        }
        float *nb = (float *)realloc(*buf, next * sizeof(float));
        if (!nb) {
            return 0;
        }
        *buf = nb;
        *cap = next;
    }
    memcpy(*buf + *len, src, n * sizeof(float));
    *len += n;
    return 1;
}

static void build_lang_candidates(char *out, size_t cap) {
    out[0] = 0;
    pthread_mutex_lock(&g.mu);
    for (int i = 0; i < g.lang_count && g.langs[i][0]; i++) {
        size_t used = strlen(out);
        int n = snprintf(out + used, cap > used ? cap - used : 0, "%s%s", i ? "," : "", g.langs[i]);
        if (n < 0 || (size_t)n >= (cap > used ? cap - used : 0)) {
            break;
        }
    }
    pthread_mutex_unlock(&g.mu);
    if (!out[0]) {
        snprintf(out, cap, "en,es,it,pt");
    }
}

// --------------------------------------------------------- capture thread ---

static void *worker_main(void *arg) {
    (void)arg;
    set_status("LOADING");
    if (!g_models && !load_models_from_disk()) {
        atomic_store(&g_running, 0);
        return NULL;
    }
    if (!atomic_load(&g_running)) {
        return NULL;
    }

    char lang[32];
    pthread_mutex_lock(&g.mu);
    snprintf(lang, sizeof lang, "%s", g.lang);
    pthread_mutex_unlock(&g.mu);
    int auto_mode = is_auto_lang(lang);

    char err[512] = "";
    tinyasr_session *session = NULL;
    if (auto_mode) {
        if (!load_lid_from_disk()) {
            atomic_store(&g_running, 0);
            return NULL;
        }
    } else {
        session = tinyasr_session_new(g_models, lang, NULL, 0, 0, err, sizeof err);
        if (!session) {
            set_error_status("ERROR", err[0] ? err : "session failed");
            atomic_store(&g_running, 0);
            return NULL;
        }
    }

    char candidates[256];
    build_lang_candidates(candidates, sizeof candidates);
    float *abuf = NULL;
    size_t alen = 0;
    size_t acap = 0;
    float preroll[TASR_AUTO_PREROLL_CHUNKS * TASR_CHUNK_SAMPLES];
    size_t preroll_len = 0;
    size_t speech_chunks = 0;
    size_t silence_chunks = 0;
    size_t detect_wait = 0;
    int started = 0;

    pa_sample_spec ss;
    ss.format = PA_SAMPLE_FLOAT32LE;
    ss.rate = 16000;
    ss.channels = 1;
    pa_buffer_attr attr;
    memset(&attr, 0, sizeof attr);
    attr.maxlength = (uint32_t)-1;
    attr.tlength = (uint32_t)-1;
    attr.prebuf = (uint32_t)-1;
    attr.minreq = (uint32_t)-1;
    attr.fragsize = (uint32_t)(640u * sizeof(float));

    int perr = 0;
    pa_simple *pa = pa_simple_new(NULL, "tinyasr-blood", PA_STREAM_RECORD, NULL, "speech",
                                  &ss, NULL, &attr, &perr);
    if (!pa) {
        char msg[512];
        snprintf(msg, sizeof msg, "microphone: %s", pa_strerror(perr));
        set_error_status("MIC ERROR", msg);
        tinyasr_session_free(session);
        free(abuf);
        atomic_store(&g_running, 0);
        return NULL;
    }

    pthread_mutex_lock(&g.mu);
    g.error[0] = 0;
    snprintf(g.status, sizeof g.status, "%s", atomic_load(&g_paused) ? "PAUSED" : "LISTENING");
    pthread_mutex_unlock(&g.mu);

    int paused_prev = 0;
    float pcm[TASR_CHUNK_SAMPLES];
    while (atomic_load(&g_running)) {
        if (pa_simple_read(pa, pcm, sizeof pcm, &perr) < 0) {
            char msg[512];
            snprintf(msg, sizeof msg, "microphone read: %s", pa_strerror(perr));
            set_error_status("MIC ERROR", msg);
            break;
        }
        // While paused the microphone stream is still drained, but nothing is
        // recognized, displayed or forwarded. The session is discarded so
        // resuming starts from a clean utterance boundary.
        if (atomic_load(&g_paused)) {
            if (!paused_prev) {
                tinyasr_session_free(session);
                session = NULL;
                alen = 0;
                preroll_len = 0;
                speech_chunks = 0;
                silence_chunks = 0;
                detect_wait = 0;
                started = 0;
                reset_transcript();
                reset_levels();
                set_status("PAUSED");
            }
            paused_prev = 1;
            continue;
        }
        if (paused_prev) {
            if (!auto_mode) {
                tinyasr_session_free(session);
                session = tinyasr_session_new(g_models, lang, NULL, 0, 0, err, sizeof err);
                if (!session) {
                    set_error_status("ERROR", err[0] ? err : "session failed");
                    break;
                }
            }
            pthread_mutex_lock(&g.mu);
            g.error[0] = 0;
            snprintf(g.status, sizeof g.status, "LISTENING");
            pthread_mutex_unlock(&g.mu);
            paused_prev = 0;
        }
        size_t got = sizeof pcm / sizeof pcm[0];
        int active = update_levels(pcm, got);
        if (!auto_mode) {
            const char *json = tinyasr_session_push(session, pcm, got);
            parse_events(json);
            continue;
        }
        // AUTO mode buffers speech until tinylid can choose one language from
        // the model, then replays it into a session fixed to that language.
        // A pause finishes the session so the next utterance is detected anew.
        if (session) {
            const char *json = tinyasr_session_push(session, pcm, got);
            parse_events(json);
            if (active) {
                silence_chunks = 0;
            } else {
                silence_chunks++;
            }
            if (silence_chunks >= TASR_AUTO_END_SILENCE_CHUNKS) {
                const char *fin = tinyasr_session_finish(session);
                parse_events(fin);
                tinyasr_session_free(session);
                session = NULL;
                alen = 0;
                preroll_len = 0;
                speech_chunks = 0;
                silence_chunks = 0;
                detect_wait = 0;
                started = 0;
            }
            continue;
        }
        if (!started) {
            if (active) {
                started = 1;
                if (preroll_len > 0 && !float_buf_append(&abuf, &alen, &acap, preroll, preroll_len)) {
                    set_error_status("ERROR", "out of memory");
                    break;
                }
                preroll_len = 0;
                if (!float_buf_append(&abuf, &alen, &acap, pcm, got)) {
                    set_error_status("ERROR", "out of memory");
                    break;
                }
                speech_chunks = 1;
                silence_chunks = 0;
            } else {
                size_t cap = sizeof preroll / sizeof preroll[0];
                if (got >= cap) {
                    memcpy(preroll, pcm + (got - cap), cap * sizeof(float));
                    preroll_len = cap;
                } else {
                    if (preroll_len + got > cap) {
                        size_t drop = preroll_len + got - cap;
                        memmove(preroll, preroll + drop, (preroll_len - drop) * sizeof(float));
                        preroll_len -= drop;
                    }
                    memcpy(preroll + preroll_len, pcm, got * sizeof(float));
                    preroll_len += got;
                }
                continue;
            }
        } else {
            if (!float_buf_append(&abuf, &alen, &acap, pcm, got)) {
                set_error_status("ERROR", "out of memory");
                break;
            }
            if (active) {
                speech_chunks++;
                silence_chunks = 0;
            } else {
                silence_chunks++;
            }
        }
        if (detect_wait > 0) {
            detect_wait--;
        }
        int eligible = speech_chunks >= TASR_AUTO_DETECT_CHUNKS ||
                       (speech_chunks >= TASR_AUTO_SHORT_CHUNKS && silence_chunks >= TASR_AUTO_PAUSE_CHUNKS) ||
                       alen >= TASR_AUTO_BUF_MAX_SAMPLES;
        if (!eligible || detect_wait > 0) {
            if (silence_chunks >= TASR_AUTO_END_SILENCE_CHUNKS) {
                alen = 0;
                speech_chunks = 0;
                silence_chunks = 0;
                started = 0;
                preroll_len = 0;
                detect_wait = 0;
            }
            continue;
        }
        char detected[32] = "";
        float prob = 0.0f;
        int found = g_lid ? tinylid_detect(g_lid, abuf, alen, candidates, detected, sizeof detected, &prob) : 0;
        if (found == 1 && detected[0]) {
            session = tinyasr_session_new(g_models, detected, NULL, 0, 0, err, sizeof err);
            if (!session) {
                set_error_status("ERROR", err[0] ? err : "session failed");
                break;
            }
            const char *json = tinyasr_session_push(session, abuf, alen);
            parse_events(json);
            alen = 0;
            preroll_len = 0;
            speech_chunks = 0;
            silence_chunks = 0;
            detect_wait = 0;
            started = 0;
        } else if (silence_chunks >= TASR_AUTO_END_SILENCE_CHUNKS) {
            alen = 0;
            speech_chunks = 0;
            silence_chunks = 0;
            detect_wait = 0;
            started = 0;
            preroll_len = 0;
        } else {
            detect_wait = TASR_AUTO_RETRY_CHUNKS;
        }
    }

    pa_simple_free(pa);
    tinyasr_session_free(session);
    free(abuf);
    return NULL;
}

static void stop_worker(void) {
    atomic_store(&g_running, 0);
    if (g_thread_live) {
        pthread_join(g_thread, NULL);
        g_thread_live = 0;
    }
}

static int start_worker(void) {
    if (g_thread_live) {
        stop_worker();
    }
    atomic_store(&g_running, 1);
    if (pthread_create(&g_thread, NULL, worker_main, NULL) != 0) {
        atomic_store(&g_running, 0);
        set_error_status("ERROR", "cannot start audio thread");
        return -1;
    }
    g_thread_live = 1;
    return 0;
}

// --------------------------------------------------------------- C API -----

int tasr_start(const char *asr_path, const char *vad_path, const char *lang) {
    stop_worker();
    if (asr_path && *asr_path && g_loaded_asr[0] && strcmp(asr_path, g_loaded_asr) != 0) {
        if (g_models) {
            tinyasr_free(g_models);
            g_models = NULL;
        }
        g_loaded_asr[0] = 0;
    }
    atomic_store(&g_paused, 0);
    out_reset_all();
    pthread_mutex_lock(&g_out.mu);
    g_out.paused = 0;
    out_set_error_locked("");
    out_check_available_locked();
    pthread_cond_broadcast(&g_out.cv);
    pthread_mutex_unlock(&g_out.mu);
    (void)out_ensure_thread();
    if (!g_models) {
        pthread_mutex_lock(&g.mu);
        g.lang_count = 0;
        pthread_mutex_unlock(&g.mu);
    }
    pthread_mutex_lock(&g.mu);
    if (asr_path && *asr_path) snprintf(g_asr_path, sizeof g_asr_path, "%s", asr_path);
    if (vad_path && *vad_path) snprintf(g_vad_path, sizeof g_vad_path, "%s", vad_path);
    if (lang && *lang) snprintf(g.lang, sizeof g.lang, "%s", is_auto_lang(lang) ? "auto" : lang);
    snprintf(g.status, sizeof g.status, "LOADING");
    g.error[0] = 0;
    pthread_mutex_unlock(&g.mu);
    reset_transcript();
    reset_levels();
    return start_worker();
}

void tasr_stop(void) {
    stop_worker();
    out_stop_thread();
    if (g_lid) {
        tinylid_free(g_lid);
        g_lid = NULL;
    }
    if (g_models) {
        tinyasr_free(g_models);
        g_models = NULL;
    }
    set_status("STOPPED");
}

int tasr_set_lang(const char *lang) {
    if (!lang || !*lang) {
        return -1;
    }
    int ok = is_auto_lang(lang) ? 1 : 0;
    pthread_mutex_lock(&g.mu);
    for (int i = 0; !ok && i < g.lang_count; i++) {
        if (strcasecmp(g.langs[i], lang) == 0) {
            ok = 1;
            break;
        }
    }
    if (g.lang_count == 0) {
        ok = 1;
    }
    if (ok) {
        snprintf(g.lang, sizeof g.lang, "%s", is_auto_lang(lang) ? "auto" : lang);
        snprintf(g.status, sizeof g.status, "LOADING");
        g.error[0] = 0;
    }
    pthread_mutex_unlock(&g.mu);
    if (!ok) {
        return -1;
    }
    stop_worker();
    out_reset_all();
    reset_transcript();
    reset_levels();
    return start_worker();
}

void tasr_clear(void) {
    stop_worker();
    out_reset_all();
    reset_transcript();
    reset_levels();
    pthread_mutex_lock(&g.mu);
    if (g_models) {
        snprintf(g.status, sizeof g.status, "LOADING");
        g.error[0] = 0;
        meta_changed_locked();
    }
    pthread_mutex_unlock(&g.mu);
    if (g_models) {
        start_worker();
    } else {
        (void)tasr_start(NULL, NULL, NULL);
    }
}

int tasr_retry(void) {
    if (!g_models) {
        return tasr_start(NULL, NULL, NULL);
    }
    char lang[32];
    pthread_mutex_lock(&g.mu);
    snprintf(lang, sizeof lang, "%s", g.lang);
    pthread_mutex_unlock(&g.mu);
    return tasr_set_lang(lang);
}

void tasr_set_paused(int paused) {
    int p = paused ? 1 : 0;
    atomic_store(&g_paused, p);
    if (!p) {
        return;
    }
    reset_transcript();
    reset_levels();
    pthread_mutex_lock(&g.mu);
    if (strcmp(g.status, "ERROR") != 0 && strcmp(g.status, "MIC ERROR") != 0 &&
        strcmp(g.status, "STOPPED") != 0) {
        snprintf(g.status, sizeof g.status, "PAUSED");
        meta_changed_locked();
    }
    pthread_mutex_unlock(&g.mu);
}

uint32_t tasr_version(void) {
    return tinyasr_version();
}

int tasr_lang_count(void) {
    pthread_mutex_lock(&g.mu);
    int n = g.lang_count;
    pthread_mutex_unlock(&g.mu);
    return n;
}

const char *tasr_lang_at(uint32_t i) {
    pthread_mutex_lock(&g.mu);
    if (i < (uint32_t)g.lang_count) {
        snprintf(g_ret_lang, sizeof g_ret_lang, "%s", g.langs[i]);
    } else {
        g_ret_lang[0] = 0;
    }
    pthread_mutex_unlock(&g.mu);
    return g_ret_lang;
}

const char *tasr_lang(void) {
    pthread_mutex_lock(&g.mu);
    snprintf(g_ret_lang, sizeof g_ret_lang, "%s", g.lang);
    pthread_mutex_unlock(&g.mu);
    return g_ret_lang;
}

const char *tasr_status(void) {
    pthread_mutex_lock(&g.mu);
    snprintf(g_ret_status, sizeof g_ret_status, "%s", g.status);
    pthread_mutex_unlock(&g.mu);
    return g_ret_status;
}

const char *tasr_error(void) {
    pthread_mutex_lock(&g.mu);
    snprintf(g_ret_error, sizeof g_ret_error, "%s", g.error);
    pthread_mutex_unlock(&g.mu);
    return g_ret_error;
}

uint64_t tasr_snapshot(void) {
    pthread_mutex_lock(&g.mu);
    memcpy(g_snap_committed, g.committed, g.committed_len + 1);
    size_t len = strlen(g.partial);
    memcpy(g_snap_partial, g.partial, len + 1);
    uint64_t v = g.rev;
    pthread_mutex_unlock(&g.mu);
    return v;
}

const char *tasr_snapshot_committed(void) {
    return g_snap_committed;
}

const char *tasr_snapshot_partial(void) {
    return g_snap_partial;
}

float tasr_level(void) {
    pthread_mutex_lock(&g.mu);
    float v = g.level;
    pthread_mutex_unlock(&g.mu);
    return v;
}

int tasr_speaking(void) {
    pthread_mutex_lock(&g.mu);
    int v = g.speaking;
    pthread_mutex_unlock(&g.mu);
    return v;
}

float tasr_eou(void) {
    pthread_mutex_lock(&g.mu);
    float v = g.eou;
    pthread_mutex_unlock(&g.mu);
    return v;
}

uint32_t tasr_bar_count(void) {
    return TASR_BARS;
}

float tasr_bar(uint32_t i) {
    if (i >= TASR_BARS) {
        return 0.0f;
    }
    pthread_mutex_lock(&g.mu);
    float v = g.bars[i];
    pthread_mutex_unlock(&g.mu);
    return v;
}

int tasr_out_set_enabled(int on) {
    if (on) {
        (void)out_ensure_thread();
    }
    pthread_mutex_lock(&g_out.mu);
    if (on) {
        out_set_error_locked("");
        out_check_available_locked();
    }
    g_out.enabled = on ? 1 : 0;
    pid_t pid = out_reset_locked();
    pthread_cond_broadcast(&g_out.cv);
    pthread_mutex_unlock(&g_out.mu);
    if (pid > 0) {
        kill(pid, SIGTERM);
    }
    return 0;
}

void tasr_out_set_paused(int paused) {
    int p = paused ? 1 : 0;
    pid_t pid = 0;
    pthread_mutex_lock(&g_out.mu);
    if (p != g_out.paused) {
        g_out.paused = p;
        if (p) {
            pid = out_reset_locked();
        }
        pthread_cond_broadcast(&g_out.cv);
    }
    pthread_mutex_unlock(&g_out.mu);
    if (pid > 0) {
        kill(pid, SIGTERM);
    }
}

int tasr_out_available(void) {
    pthread_mutex_lock(&g_out.mu);
    int v = g_out.available;
    pthread_mutex_unlock(&g_out.mu);
    return v;
}

const char *tasr_out_error(void) {
    pthread_mutex_lock(&g_out.mu);
    snprintf(g_ret_out_error, sizeof g_ret_out_error, "%s", g_out.error);
    pthread_mutex_unlock(&g_out.mu);
    return g_ret_out_error;
}
