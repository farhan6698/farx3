// Farx - Android JNI bridge.
// Runs Farx source from a Java String, capturing all output.
#include <jni.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/pipeline.h"
#include "runtime/vm.h"

static JavaVM *g_jvm = NULL;

/* capture vm_write output into a Java-side buffer */
typedef struct {
    jobject callback;
    JNIEnv *env;
} OutputCtx;

static void jni_write(VM *vm, const char *data, size_t len) {
    (void)vm;
    OutputCtx *ctx = (OutputCtx *)vm->write_ctx;
    if (!ctx || !ctx->env || !ctx->callback) return;
    JNIEnv *env = ctx->env;
    jclass cls = (*env)->GetObjectClass(env, ctx->callback);
    jmethodID mid = (*env)->GetMethodID(env, cls, "onOutput", "(Ljava/lang/String;)V");
    if (mid) {
        jstring s = (*env)->NewStringUTF(env, data);
        (*env)->CallVoidMethod(env, ctx->callback, mid, s);
        (*env)->DeleteLocalRef(env, s);
    }
    (*env)->DeleteLocalRef(env, cls);
}

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)reserved;
    g_jvm = vm;
    return JNI_VERSION_1_6;
}

/*
 * Class:     com_farx_lang_FarxEngine
 * Method:    runSource
 * Signature: (Ljava/lang/String;Ljava/lang/Object;)I
 * Returns: process exit code (0 = ok, 1 = compile error, 70 = runtime error)
 */
JNIEXPORT jint JNICALL
Java_com_farx_lang_FarxEngine_runSource(JNIEnv *env, jclass clazz,
                                        jstring source, jobject sink) {
    (void)clazz;
    const char *src = (*env)->GetStringUTFChars(env, source, NULL);
    if (!src) return 1;

    VM *vm = pipeline_create_vm();
    vm->write_fn = jni_write;
    OutputCtx ctx;
    ctx.env = env;
    ctx.callback = sink;
    vm->write_ctx = &ctx;

    CompileOptions opts;
    memset(&opts, 0, sizeof(opts));
    Errors errs;
    memset(&errs, 0, sizeof(errs));
    BcModule *m = pipeline_compile_source(src, "main", "main.fx", opts, NULL, &errs);

    jint code = 0;
    if (!m || errs.len) {
        /* report compile errors through the sink */
        for (int i = 0; i < errs.len; i++) {
            char buf[1024];
            snprintf(buf, sizeof(buf), "%s:%d:%d: error: %s\n",
                     errs.items[i].file ? errs.items[i].file : "main.fx",
                     errs.items[i].line, errs.items[i].col, errs.items[i].msg);
            jni_write(vm, buf, strlen(buf));
        }
        code = 1;
    } else {
        code = (jint)vm_run_module(vm, m, 0, NULL);
    }

    errors_free(&errs);
    vm_destroy(vm);
    (*env)->ReleaseStringUTFChars(env, source, src);
    return code;
}

JNIEXPORT jstring JNICALL
Java_com_farx_lang_FarxEngine_version(JNIEnv *env, jclass clazz) {
    (void)clazz;
    return (*env)->NewStringUTF(env, FARX_VERSION);
}
