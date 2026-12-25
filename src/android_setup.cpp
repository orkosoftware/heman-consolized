// Android only: what SetupActivity.java needs from setup.cpp.
#include "rt.h"
#include "setup.h"
#include <atomic>
#include <jni.h>

static std::atomic<float> g_progress{0};
static std::string str(JNIEnv* e, jstring s) {
    const char* c = e->GetStringUTFChars(s, nullptr);
    std::string r = c ? c : "";
    if (c) e->ReleaseStringUTFChars(s, c);
    return r;
}
#define SETUP(ret, name) extern "C" JNIEXPORT ret JNICALL Java_com_orkosoftware_hemanconsolized_SetupActivity_##name
SETUP(jstring, check)(JNIEnv* e, jclass, jint kind, jstring path) {
    setup::Check c = kind == 0 ? setup::check_apk(str(e, path)) : setup::check_obb(str(e, path));
    return e->NewStringUTF(((c.ok ? "1" : "0") + c.message).c_str());
}
SETUP(jstring, install)(JNIEnv* e, jclass, jstring apk, jstring obb, jstring dir) {
    std::string err;
    g_progress = 0;
    setup::Found f;
    f.apk = str(e, apk);
    f.obb = str(e, obb);
    bool ok = setup::install(f, str(e, dir), [](float p) { g_progress = p; }, err);
    return e->NewStringUTF(ok ? "" : err.empty() ? "Setup failed." : err.c_str());
}
SETUP(jfloat, progress)(JNIEnv*, jclass) { return g_progress; }
