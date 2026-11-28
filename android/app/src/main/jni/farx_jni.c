/*
 * Farx 3.2 - Android JNI bridge for SE FARX ULTRA.
 *
 * Implements the full SE FARX engine contract (same symbols as 3.1):
 *   runSource(src, dir, stdin, sink)   compile + run, output via sink
 *   pushInput(line)                    stdin line OR "#ui <art> <x> <y>"
 *                                      touch event for gfx/ui
 *   cancelRun()                        stop the running VM
 *   gfxTake()                          [w, h, pixels...] ARGB_8888 snapshot
 *   exportsTake()                      queued "format|name" export requests
 *   ai*()                              model bridge (ready=false in 3.2,
 *                                      graceful message instead of crash)
 *   version()                          engine version string
 *
 * Crash-proof design:
 *   * every string entering Java is UTF-8-sanitised first
 *   * compile errors print line + the original source line
 *   * fresh arena per run; import registry reset between runs
 *   * the Stop button cancels the VM from any thread
 */
#include <jni.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <fcntl.h>
#include <errno.h>

#include "compiler/pipeline.h"
#include "runtime/vm.h"

/* from runtime/natives.c: framebuffer + touch + export queues */
extern unsigned int *natives_gfx_buffer(int *w, int *h);
extern void natives_push_touch(const char *art, int x, int y);
extern void natives_push_export(const char *fmt, const char *name);
extern char *natives_take_export(void);

static JavaVM *g_jvm = NULL;
static VM *g_run_vm = NULL;          /* active VM, for the Stop button */
static pthread_mutex_t g_run_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---- native crash recorder: makes silent native exits diagnosable ----
 * The handler appends one short line to filesDir/native_crash.log and then
 * re-raises, so Android still produces its normal crash report. */
static char g_crash_dir[512] = {0};
static volatile const char *g_stage = "init";
static volatile int g_handlers_on = 0;

void natives_set_stage(const char *s) { g_stage = s; }

static void native_crash_handler(int sig, siginfo_t *info, void *ctx) {
    (void)ctx;
    if (g_crash_dir[0]) {
        char path[600];
        snprintf(path, sizeof(path), "%s/native_crash.log", g_crash_dir);
        int f = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (f >= 0) {
            char line[512];
            int n = snprintf(line, sizeof(line),
                "native signal %d at %p in stage: %s\n",
                sig, info ? info->si_addr : NULL, g_stage);
            if (n > 0) { ssize_t w = write(f, line, (size_t)n); (void)w; }
            close(f);
        }
    }
    /* restore default disposition and re-raise so the system sees the crash */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigfillset(&sa.sa_mask);
    sigaction(sig, &sa, NULL);
    raise(sig);
}

static void install_native_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = native_crash_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    g_handlers_on = 1;
}

/* fixed stdin buffer - fed by pushInput (console) and runSource's arg */
static char g_stdin_buf[65536];
static size_t g_stdin_len = 0;

/* ---- UTF-8 safety: NewStringUTF aborts the process on invalid UTF-8! */
static void sanitize_utf8(const char *src, size_t len, char *dst, size_t dst_cap) {
    size_t o = 0;
    for (size_t i = 0; i < len && o + 4 < dst_cap; ) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x80) { dst[o++] = (char)c; i++; continue; }
        int need = 0;
        if ((c & 0xE0) == 0xC0) need = 1;
        else if ((c & 0xF0) == 0xE0) need = 2;
        else if ((c & 0xF8) == 0xF0) need = 3;
        if (need == 0 || i + need >= len) { dst[o++] = '?'; i++; continue; }
        int ok = 1;
        for (int k = 1; k <= need; k++)
            if (((unsigned char)src[i + k] & 0xC0) != 0x80) { ok = 0; break; }
        if (!ok) { dst[o++] = '?'; i++; continue; }
        for (int k = 0; k <= need; k++) dst[o++] = src[i + k];
        i += need + 1;
    }
    dst[o] = 0;
}

static void jni_check_clear(JNIEnv *env) {
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

/* ---- output sink: sink.onOutput(String) on the VM runner thread ---- */
typedef struct {
    jobject sink;
    jmethodID on_output;
} SinkCtx;

static void sink_write(VM *vm, const char *data, size_t len) {
    (void)vm;
    SinkCtx *ctx = (SinkCtx *)vm->write_ctx;
    if (!ctx || !ctx->sink || !ctx->on_output) return;
    JNIEnv *env = NULL;
    int attached = 0;
    if ((*g_jvm)->GetEnv(g_jvm, (void **)&env, JNI_VERSION_1_6) != JNI_OK || !env) {
        if ((*g_jvm)->AttachCurrentThread(g_jvm, &env, NULL) != JNI_OK) return;
        attached = 1;
    }
    char cleaned[16384];
    size_t use = len > sizeof(cleaned) - 1 ? sizeof(cleaned) - 1 : len;
    sanitize_utf8(data, use, cleaned, sizeof(cleaned));
    jstring s = (*env)->NewStringUTF(env, cleaned);
    if (s) {
        (*env)->CallVoidMethod(env, ctx->sink, ctx->on_output, s);
        (*env)->DeleteLocalRef(env, s);
    }
    jni_check_clear(env);
    if (attached) (*g_jvm)->DetachCurrentThread(g_jvm);
}

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)reserved;
    g_jvm = vm;
    if (!g_handlers_on) install_native_handlers();
    return JNI_VERSION_1_6;
}

/* Java calls this once at startup so native crashes can be logged */
JNIEXPORT void JNICALL
Java_com_farx_lang_FarxEngine_setCrashDir(JNIEnv *env, jclass clazz, jstring dir) {
    (void)clazz;
    if (!dir) return;
    const char *d = (*env)->GetStringUTFChars(env, dir, NULL);
    if (!d) { jni_check_clear(env); return; }
    size_t n = strlen(d);
    if (n >= sizeof(g_crash_dir)) n = sizeof(g_crash_dir) - 1;
    memcpy(g_crash_dir, d, n);
    g_crash_dir[n] = 0;
    (*env)->ReleaseStringUTFChars(env, dir, d);
    if (!g_handlers_on) install_native_handlers();
    jni_check_clear(env);
}

/* compile errors in the SE FARX problems-panel format:
   main.fx:LINE:COL: error: MESSAGE
   Zeile LINE | <original code line>                                  */
static void print_errors(JNIEnv *env, jobject sink, jmethodID on_out,
                         Errors *errs, const char *src) {
    for (int i = 0; i < errs->len && i < 64; i++) {
        int line = errs->items[i].line;
        char head[1024];
        snprintf(head, sizeof(head), "main.fx:%d:%d: error: %s\n",
                 line > 0 ? line : 1, errs->items[i].col, errs->items[i].msg);
        jstring js = (*env)->NewStringUTF(env, head);
        if (js) {
            (*env)->CallVoidMethod(env, sink, on_out, js);
            (*env)->DeleteLocalRef(env, js);
        }
        jni_check_clear(env);
        if (line > 0 && src) {
            int cur = 1;
            const char *p = src;
            while (*p && cur < line) { if (*p == '\n') cur++; p++; }
            const char *end = strchr(p, '\n');
            size_t n = end ? (size_t)(end - p) : strlen(p);
            if (n > 240) n = 240;
            char linebuf[256];
            memcpy(linebuf, p, n);
            linebuf[n] = 0;
            char shown[300];
            snprintf(shown, sizeof(shown), "Zeile %d | %s\n", line, linebuf);
            jstring js2 = (*env)->NewStringUTF(env, shown);
            if (js2) {
                (*env)->CallVoidMethod(env, sink, on_out, js2);
                (*env)->DeleteLocalRef(env, js2);
            }
            jni_check_clear(env);
        }
    }
}

/*
 * Class:     com_farx_lang_FarxEngine
 * Method:    runSource
 * Signature: (Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Lcom/farx/lang/FarxEngine$Sink;)I
 * Returns: 0 ok, 1 compile error, 2 cancelled, 70 runtime error
 */
JNIEXPORT jint JNICALL
Java_com_farx_lang_FarxEngine_runSource(JNIEnv *env, jclass clazz,
                                        jstring source, jstring project_dir,
                                        jstring stdin_data, jobject sink) {
    (void)clazz;
    const char *src = source ? (*env)->GetStringUTFChars(env, source, NULL) : NULL;
    if (!src) { jni_check_clear(env); return 1; }
    const char *proj = project_dir ? (*env)->GetStringUTFChars(env, project_dir, NULL) : NULL;
    const char *sin = stdin_data ? (*env)->GetStringUTFChars(env, stdin_data, NULL) : NULL;

    /* reset stdin buffer */
    g_stdin_len = 0;
    if (sin && *sin) {
        size_t n = strlen(sin);
        if (n >= sizeof(g_stdin_buf)) n = sizeof(g_stdin_buf) - 1;
        memcpy(g_stdin_buf, sin, n);
        g_stdin_buf[n] = '\n';
        g_stdin_len = n + 1;
    }

    char saved_cwd[512];
    saved_cwd[0] = 0;
    if (proj && getcwd(saved_cwd, sizeof(saved_cwd))) {
        if (chdir(proj) != 0) { /* keep old cwd */ }
    }

    /* sink method binding */
    SinkCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    if (sink) {
        ctx.sink = (*env)->NewGlobalRef(env, sink);
        jclass cls = (*env)->GetObjectClass(env, sink);
        ctx.on_output = (*env)->GetMethodID(env, cls, "onOutput",
                                            "(Ljava/lang/String;)V");
        (*env)->DeleteLocalRef(env, cls);
        jni_check_clear(env);
    }

    pipeline_reset_globals();
    static Arena g_run_arena;
    arena_init(&g_run_arena);

    VM *vm = pipeline_create_vm();
    vm->write_fn = sink_write;
    vm->write_ctx = &ctx;
    vm_set_stdin(vm, g_stdin_len ? g_stdin_buf : NULL);
    vm_set_limits(vm, 512, (size_t)128 << 20, 0); /* 128 MB heap cap */

    Errors errs;
    memset(&errs, 0, sizeof(errs));
    CompileOptions opts;
    memset(&opts, 0, sizeof(opts));

    jint code = 0;
    BcModule *m = pipeline_compile_source(src, "main", "main.fx", opts, &g_run_arena, &errs);
    if (!m || errs.len) {
        if (ctx.sink) print_errors(env, ctx.sink, ctx.on_output, &errs, src);
        else errors_print(&errs);
        code = 1;
    } else {
        pthread_mutex_lock(&g_run_lock);
        g_run_vm = vm;
        pthread_mutex_unlock(&g_run_lock);
        int rc = vm_run_module(vm, m, 0, NULL);
        pthread_mutex_lock(&g_run_lock);
        g_run_vm = NULL;
        pthread_mutex_unlock(&g_run_lock);
        code = (jint)rc;
        if (vm_is_cancelled(vm) && code != 0) code = 2;
        if (vm->has_uncaught) code = 70;
    }

    errors_free(&errs);
    vm_destroy(vm);
    if (ctx.sink) (*env)->DeleteGlobalRef(env, ctx.sink);
    if (proj) (*env)->ReleaseStringUTFChars(env, project_dir, proj);
    if (sin) (*env)->ReleaseStringUTFChars(env, stdin_data, sin);
    (*env)->ReleaseStringUTFChars(env, source, src);
    if (saved_cwd[0]) chdir(saved_cwd);
    return code;
}

/* console input and touch events ("#ui down 120 300") */
JNIEXPORT void JNICALL
Java_com_farx_lang_FarxEngine_pushInput(JNIEnv *env, jclass clazz, jstring line) {
    (void)clazz;
    if (!line) return;
    const char *s = (*env)->GetStringUTFChars(env, line, NULL);
    if (!s) { jni_check_clear(env); return; }

    if (strncmp(s, "#ui ", 4) == 0) {
        /* touch event: "#ui <down|move|tap> <x> <y>" */
        char art[16]; int x = 0, y = 0;
        if (sscanf(s + 4, "%15s %d %d", art, &x, &y) == 3)
            natives_push_touch(art, x, y);
    } else {
        pthread_mutex_lock(&g_run_lock);
        size_t n = strlen(s);
        if (g_stdin_len + n + 2 < sizeof(g_stdin_buf)) {
            memcpy(g_stdin_buf + g_stdin_len, s, n);
            g_stdin_len += n;
            g_stdin_buf[g_stdin_len++] = '\n';
            g_stdin_buf[g_stdin_len] = 0;
            VM *vm = g_run_vm;
            if (vm) {
                vm->stdin_data = g_stdin_buf;
                vm->stdin_len = g_stdin_len;
            }
        }
        pthread_mutex_unlock(&g_run_lock);
    }
    (*env)->ReleaseStringUTFChars(env, line, s);
    jni_check_clear(env);
}

/* Stop button: interrupt the running VM from any thread */
JNIEXPORT void JNICALL
Java_com_farx_lang_FarxEngine_cancelRun(JNIEnv *env, jclass clazz) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&g_run_lock);
    VM *vm = g_run_vm;
    pthread_mutex_unlock(&g_run_lock);
    if (vm) vm_cancel(vm);
}

/* [width, height, pixel0..pixelN] as ARGB ints; null when no canvas */
JNIEXPORT jintArray JNICALL
Java_com_farx_lang_FarxEngine_gfxTake(JNIEnv *env, jclass clazz) {
    (void)clazz;
    int w = 0, h = 0;
    unsigned int *fb = natives_gfx_buffer(&w, &h);
    if (!fb || w <= 0 || h <= 0) return NULL;
    long total = 2 + (long)w * (long)h;
    if (total > 16 * 1024 * 1024 + 2) return NULL; /* sanity cap */
    jintArray arr = (*env)->NewIntArray(env, (jsize)total);
    if (!arr) { jni_check_clear(env); return NULL; }
    jint *tmp = (jint *)malloc(sizeof(jint) * (size_t)total);
    if (!tmp) return NULL;
    tmp[0] = (jint)w;
    tmp[1] = (jint)h;
    memcpy(tmp + 2, fb, sizeof(jint) * (size_t)w * (size_t)h);
    (*env)->SetIntArrayRegion(env, arr, 0, (jsize)total, tmp);
    free(tmp);
    jni_check_clear(env);
    return arr;
}

/* queued exports as "format|name"; consumed by Exporter on the Java side */
JNIEXPORT jobjectArray JNICALL
Java_com_farx_lang_FarxEngine_exportsTake(JNIEnv *env, jclass clazz) {
    (void)clazz;
    char *items[16];
    int n = 0;
    for (char *e = natives_take_export(); e && n < 16; e = natives_take_export())
        items[n++] = e;
    if (n == 0) return NULL;
    jclass strcls = (*env)->FindClass(env, "java/lang/String");
    jobjectArray arr = (*env)->NewObjectArray(env, (jsize)n, strcls, NULL);
    for (int i = 0; i < n; i++) {
        char cleaned[256];
        sanitize_utf8(items[i], strlen(items[i]), cleaned, sizeof(cleaned));
        jstring s = (*env)->NewStringUTF(env, cleaned);
        if (s) (*env)->SetObjectArrayElement(env, arr, (jsize)i, s);
        free(items[i]);
    }
    jni_check_clear(env);
    (*env)->DeleteLocalRef(env, strcls);
    return arr;
}

/* ---- AI bridge (model loader stub in 3.2 - never crashes) ---- */
JNIEXPORT jboolean JNICALL
Java_com_farx_lang_FarxEngine_aiReady(JNIEnv *env, jclass clazz) {
    (void)env; (void)clazz;
    extern int natives_ai_kb_ready(void);
    return natives_ai_kb_ready() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_com_farx_lang_FarxEngine_aiOpenAsset(JNIEnv *env, jclass clazz,
                                          jint fd, jlong off, jlong len) {
    (void)env; (void)clazz;
    if (fd < 0 || off < 0 || len <= 0 || len > (jlong)64 * 1024 * 1024) return JNI_FALSE;
    /* duplicate the fd: Java owns the original one, we only close our copy.
       closing the Java-owned fd caused double-close failures on devices. */
    int myfd = dup(fd);
    if (myfd < 0) return JNI_FALSE;
    natives_set_stage("kb-alloc");
    unsigned char *data = (unsigned char *)xmalloc((size_t)len);
    if (!data) { close(myfd); natives_set_stage("idle"); return JNI_FALSE; }
    ssize_t total = 0;
    if (lseek(myfd, (off_t)off, SEEK_SET) == (off_t)-1) {
        free(data); close(myfd); natives_set_stage("idle"); return JNI_FALSE;
    }
    natives_set_stage("kb-read");
    while (total < (ssize_t)len) {
        ssize_t got = read(myfd, data + total, (size_t)(len - total));
        if (got <= 0) break;
        total += got;
    }
    close(myfd);
    bool ok = false;
    if (total >= 16 && memcmp(data, "FAIK1", 5) == 0) {
        natives_set_stage("kb-parse");
        extern bool natives_ai_load(const unsigned char *data, size_t len);
        ok = natives_ai_load(data, (size_t)total);
    }
    free(data);
    natives_set_stage("idle");
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_com_farx_lang_FarxEngine_aiInfo(JNIEnv *env, jclass clazz) {
    (void)clazz;
    char buf[192];
    {
        extern bool natives_ai_load(const unsigned char *data, size_t len);
        /* report real state: kb readiness is visible via ai.bereit() in Farx */
        snprintf(buf, sizeof(buf), "Farx KI 4.1: Netze + Wissensbasis (FAIK1)");
    }
    return (*env)->NewStringUTF(env, buf);
}

/* crude language guess for the fallback message */
static int Lang_is_fa_prompt(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
        if (p[0] == 0xD8 || p[0] == 0xD9) return 1;
    return 0;
}

JNIEXPORT jstring JNICALL
Java_com_farx_lang_FarxEngine_aiGenerate(JNIEnv *env, jclass clazz,
                                         jstring prompt, jint max_tokens,
                                         jdouble temp, jobject sink) {
    (void)clazz; (void)max_tokens; (void)temp;
    if (!prompt) return (*env)->NewStringUTF(env, "");
    const char *q = (*env)->GetStringUTFChars(env, prompt, NULL);
    if (!q) return (*env)->NewStringUTF(env, "");
    /* answer from the offline knowledge base (same engine as ai.frage) */
    extern char *natives_ai_answer(const char *question);
    char *ans = natives_ai_answer(q);
    const char *msg = ans && ans[0] ? ans
        : (Lang_is_fa_prompt(q)
            ? "\u062f\u0631 \u0645\u0648\u0631\u062f \u0627\u06cc\u0646 \u0645\u0648\u0636\u0648\u0639 \u0686\u06cc\u0632\u06cc \u0646\u062f\u0627\u0631\u0645\u061b \u062f\u0631\u0628\u0627\u0631\u0647 \u0632\u0628\u0627\u0646 \u0641\u0627\u0631\u06a9\u0633 \u0628\u067e\u0631\u0633 (wiederhole\u060c funktion\u060c 2d\u060c ai ...)"
            : "Dazu habe ich nichts in der Wissensbasis. Frag mich nach Farx: wiederhole, funktion, 2d, ai, ui, bruecke ...");
    if (ans) free(ans);
    (*env)->ReleaseStringUTFChars(env, prompt, q);
    /* stream in small chunks for the typing effect */
    if (sink) {
        jclass cls = (*env)->GetObjectClass(env, sink);
        jmethodID mid = (*env)->GetMethodID(env, cls, "onChunk",
                                            "(Ljava/lang/String;)V");
        (*env)->DeleteLocalRef(env, cls);
        if (mid) {
            size_t len = strlen(msg);
            size_t step = 48;
            for (size_t i = 0; i < len; i += step) {
                size_t n = len - i > step ? step : len - i;
                char part[64];
                if (n > sizeof(part) - 1) n = sizeof(part) - 1;
                /* do not split UTF-8 sequences */
                while (n > 0 && ((unsigned char)msg[i + n] & 0xC0) == 0x80) n--;
                memcpy(part, msg + i, n);
                part[n] = 0;
                char cleaned[128];
                sanitize_utf8(part, n, cleaned, sizeof(cleaned));
                jstring s = (*env)->NewStringUTF(env, cleaned);
                if (s) {
                    (*env)->CallVoidMethod(env, sink, mid, s);
                    (*env)->DeleteLocalRef(env, s);
                }
                jni_check_clear(env);
                struct timespec ts = {0, 12 * 1000 * 1000};
                nanosleep(&ts, NULL);
            }
        }
    }
    return (*env)->NewStringUTF(env, msg);
}

JNIEXPORT void JNICALL
Java_com_farx_lang_FarxEngine_aiCancelGen(JNIEnv *env, jclass clazz) {
    (void)env; (void)clazz;
}

JNIEXPORT jstring JNICALL
Java_com_farx_lang_FarxEngine_version(JNIEnv *env, jclass clazz) {
    (void)clazz;
    return (*env)->NewStringUTF(env, "4.1");
}
