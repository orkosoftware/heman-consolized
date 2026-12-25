// Fake JavaVM / JNIEnv. Java-side methods of HeloActivity & friends are implemented in C++ by name.
#include "shared.h"
#include <unordered_map>
#include <memory>
#include <utility>

using namespace mem;

namespace {
struct JObj {
    enum Kind { Class, String, Array, Object } kind;
    std::string cls;   // class name (for Class/Object)
    std::string str;   // String contents
    std::vector<u32> arr;
};
struct Method { std::string cls, name, sig; bool is_static; };

std::mutex g_mtx;
std::vector<std::unique_ptr<JObj>> g_objs;   // handle = 0x50000000 + index*4
std::vector<Method> g_methods;              // id = 0x51000000 + index*4
u32 g_env = 0, g_vm = 0, g_activity_obj = 0;

u32 new_obj(JObj::Kind k, const std::string& cls, const std::string& s = {}) {
    std::lock_guard<std::mutex> lk(g_mtx);
    auto o = std::make_unique<JObj>();
    o->kind = k; o->cls = cls; o->str = s;
    g_objs.push_back(std::move(o));
    return 0x50000000 + (u32)(g_objs.size() - 1) * 4;
}
JObj* obj(u32 h) {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (h < 0x50000000 || h >= 0x51000000) return nullptr;
    u32 i = (h - 0x50000000) / 4;
    return i < g_objs.size() ? g_objs[i].get() : nullptr;
}
u32 new_string(const std::string& s) { return new_obj(JObj::String, "java/lang/String", s); }
const Method* method(u32 id) {
    std::lock_guard<std::mutex> lk(g_mtx);
    u32 i = (id - 0x51000000) / 4;
    return i < g_methods.size() ? &g_methods[i] : nullptr;
}
u32 get_method(u32 cls_h, const char* name, const char* sig, bool st) {
    JObj* c = obj(cls_h);
    std::lock_guard<std::mutex> lk(g_mtx);
    g_methods.push_back({c ? c->cls : "?", name, sig, st});
    return 0x51000000 + (u32)(g_methods.size() - 1) * 4;
}

// ---- argument source abstraction for the 3 call flavours
struct JArgs {
    int mode;  // 0 varargs (RegArgs), 1 va_list, 2 jvalue array
    RegArgs* ra = nullptr;
    VaArgs* va = nullptr;
    u32 jv = 0;
    u32 u() { if (mode == 0) return ra->u(); if (mode == 1) return va->u(); u32 v = r32(jv); jv += 8; return v; }
    u64 u64_() { if (mode == 0) return ra->u64_(); if (mode == 1) return va->u64_(); u64 v = r64(jv); jv += 8; return v; }
    float f() {
        if (mode == 2) { float x = rf(jv); jv += 8; return x; }
        u64 b = u64_(); double d; memcpy(&d, &b, 8); return (float)d;  // promoted to double
    }
    double d() { u64 b = u64_(); double x; memcpy(&x, &b, 8); return x; }
};

struct JVal { u64 bits = 0; std::string s; };
using Params = std::vector<JVal>;

Params read_params(const char* sig, JArgs& a) {
    Params ps;
    const char* s = strchr(sig, '(');
    if (!s) return ps;
    for (s++; *s && *s != ')'; s++) {
        JVal v;
        switch (*s) {
        case 'J': v.bits = a.u64_(); break;
        case 'D': { double d = a.d(); memcpy(&v.bits, &d, 8); break; }
        case 'F': { float f = a.f(); u32 b; memcpy(&b, &f, 4); v.bits = b; break; }
        case 'L': v.bits = a.u(); while (*s && *s != ';') s++; break;
        case '[': v.bits = a.u(); while (*s == '[') s++; if (*s == 'L') while (*s && *s != ';') s++; break;
        default: v.bits = a.u(); break;
        }
        if (JObj* o = obj((u32)v.bits); o && o->kind == JObj::String) v.s = o->str;
        ps.push_back(v);
    }
    return ps;
}

float g_density = 2.0f;

// ---- the Java side, by method name
u64 java_call(const Method& m, u32 self, const Params& p) {
    const std::string& n = m.name;
    auto F = [](float f) { u32 b; memcpy(&b, &f, 4); return (u64)b; };
    auto S = [](const std::string& s) { return (u64)new_string(s); };
    if (n == "getAssetRootPath") return S("/data/data/com.chillingo.heman.android.ajagplay/files");
    if (n == "getVersionName") return S("1.0.3");
    if (n == "getVersionNumber" || n == "getVersionCode") return 103;
    if (n == "getApplicationLabel") return S("He-Man");
    if (n == "getBuildType") return 0;
    if (n == "getScreenDensity") return F(g_density);
    if (n == "getShouldUseHardwareScaling") return 0;
    if (n == "needToDownloadAssets" || n == "needToAuthenticate" || n == "installerExists" ||
        n == "needToDrawDownloadProgress" || n == "hasNotification" || n == "canReviewGame" || n == "isLoggedIn" ||
        n == "isDialogStillDisplayed" || n == "showMTErrorDlg")
        return 0;
    if (n == "isInitialized") return 1;
    if (n == "onDownloadFinished") return 1;
    if (n == "getDownloadProgress") return F(1.0f);
    if (n == "getDownloadStatus" || n == "getAuthenticationStatus") return 0;
    if (n == "getZipExtractionSteps" || n == "extractNextZipFileEntry") return (u64)(u32)-1;
    if (n == "getCurrentReachabilityStatus") return 0;
    if (n == "getLastestNotificationDataParam") return (u64)(u32)-100;
    if (n == "getMasterVolume") return F(platform::master_volume());
    if (n == "getClassLoader" || n == "getWindow" || n == "getDecorView" || n == "getSystemService" ||
        n == "getWindowToken")
        return new_obj(JObj::Object, n);
    if (n == "loadClass") return new_obj(JObj::Class, p.empty() ? "?" : p[0].s);
    if (n == "hideSoftInputFromWindow" || n == "showSoftInput") return 1;
    if (n == "getPurchasedItemsToSynch") {
        u32 arr = new_obj(JObj::Array, "[Ljava/lang/String;");
        return arr;
    }
    if (n == "getProductTitle" || n == "getProductDescription" || n == "getProductPrice" || n == "getLoginResponse")
        return S("");
    // purchases / store / analytics / social: report nothing happening
    if (g_verbose) log_info("[jni] unhandled %s.%s%s -> 0", m.cls.c_str(), n.c_str(), m.sig.c_str());
    return 0;
}

void do_call(Ctx& c, u32 mid, u32 self, JArgs& a) {
    const Method* m = method(mid);
    if (!m) { log_info("[jni] bad method id %08x", mid); c.ret(0); return; }
    Params p = read_params(m->sig.c_str(), a);
    if (g_verbose) {
        std::string args;
        for (auto& v : p) args += v.s.empty() ? std::to_string((u32)v.bits) + "," : "\"" + v.s + "\",";
        log_info("[jni] %s.%s%s(%s)", m->cls.c_str(), m->name.c_str(), m->sig.c_str(), args.c_str());
    }
    u64 r = java_call(*m, self, p);
    c.ret64(r);
}

// Call*Method family: index decides receiver layout and arg flavour.
template <int I> void jni_call(Ctx& c) {
    constexpr int kind = I < 64 ? 0 : I < 94 ? 1 : 2;  // virtual, nonvirtual, static
    constexpr int base = kind == 0 ? 34 : kind == 1 ? 64 : 114;
    constexpr int flavour = (I - base) % 3;
    u32 self = c.arg(1);
    int mid_index = kind == 1 ? 3 : 2;
    u32 mid = c.arg(mid_index);
    JArgs a;
    a.mode = flavour;
    RegArgs ra(c, mid_index + 1);
    VaArgs va(c.arg(mid_index + 1));
    a.ra = &ra; a.va = &va; a.jv = c.arg(mid_index + 1);
    do_call(c, mid, self, a);
}
template <int I> void jni_newobject(Ctx& c) {
    const Method* m = method(c.arg(2));
    JObj* cl = obj(c.arg(1));
    if (g_verbose) log_info("[jni] NewObject %s %s", cl ? cl->cls.c_str() : "?", m ? m->sig.c_str() : "?");
    c.ret(new_obj(JObj::Object, cl ? cl->cls : "?"));
}

const char* jni_names[233] = {};

void jni_unimpl(Ctx& c) {
    u32 pc = c.r(15) - 4;
    log_info("[jni] unimplemented JNI function called (thunk %08x) from %s", pc, cpu::symbolize(c.r(14)).c_str());
    c.ret(0);
}

// --- individual JNI functions
void GetVersion(Ctx& c) { c.ret(0x00010006); }
void FindClass(Ctx& c) { c.ret(new_obj(JObj::Class, c.sarg(1))); }
void ExceptionOccurred(Ctx& c) { c.ret(0); }
void ExceptionDescribe(Ctx&) {}
void ExceptionClear(Ctx&) {}
void ExceptionCheck(Ctx& c) { c.ret(0); }
void PushLocalFrame(Ctx& c) { c.ret(0); }
void PopLocalFrame(Ctx& c) { c.ret(c.arg(1)); }
void NewGlobalRef(Ctx& c) { c.ret(c.arg(1)); }
void DeleteRef(Ctx&) {}
void IsSameObject(Ctx& c) { c.ret(c.arg(1) == c.arg(2)); }
void EnsureLocalCapacity(Ctx& c) { c.ret(0); }
void GetObjectClass(Ctx& c) {
    JObj* o = obj(c.arg(1));
    std::string cls = o ? o->cls : "?";
    if (c.arg(1) == g_activity_obj) cls = "com/glitchsoft/native_activity/HeloActivity";
    c.ret(new_obj(JObj::Class, cls));
}
void IsInstanceOf(Ctx& c) { c.ret(1); }
void GetMethodID(Ctx& c) { c.ret(get_method(c.arg(1), c.sarg(2), c.sarg(3), false)); }
void GetStaticMethodID(Ctx& c) { c.ret(get_method(c.arg(1), c.sarg(2), c.sarg(3), true)); }
void GetFieldID(Ctx& c) {
    if (g_verbose) log_info("[jni] GetFieldID %s %s", c.sarg(2), c.sarg(3));
    c.ret(0x52000000);
}
void GetFieldZero(Ctx& c) { c.ret64(0); }
void SetFieldNop(Ctx&) {}
void NewStringUTF(Ctx& c) { c.ret(c.arg(1) ? new_string(c.sarg(1)) : 0); }
void GetStringUTFLength(Ctx& c) { JObj* o = obj(c.arg(1)); c.ret(o ? (u32)o->str.size() : 0); }
void GetStringLength(Ctx& c) { JObj* o = obj(c.arg(1)); c.ret(o ? (u32)o->str.size() : 0); }
void GetStringUTFChars(Ctx& c) {
    JObj* o = obj(c.arg(1));
    if (c.arg(2)) w8(c.arg(2), 1);
    c.ret(mem::strdup(o ? o->str.c_str() : ""));
}
void ReleaseStringUTFChars(Ctx& c) { mem::free(c.arg(2)); }
void GetStringUTFRegion(Ctx& c) {
    JObj* o = obj(c.arg(1));
    std::string s = o ? o->str.substr(c.arg(2), c.arg(3)) : "";
    memcpy(ptr(c.arg(4)), s.c_str(), s.size() + 1);
}
void GetArrayLength(Ctx& c) { JObj* o = obj(c.arg(1)); c.ret(o ? (u32)o->arr.size() : 0); }
void NewObjectArray(Ctx& c) {
    u32 h = new_obj(JObj::Array, "[Ljava/lang/Object;");
    obj(h)->arr.assign(c.arg(1), c.arg(3));
    c.ret(h);
}
void GetObjectArrayElement(Ctx& c) { JObj* o = obj(c.arg(1)); c.ret(o && c.arg(2) < o->arr.size() ? o->arr[c.arg(2)] : 0); }
void SetObjectArrayElement(Ctx& c) { JObj* o = obj(c.arg(1)); if (o && c.arg(2) < o->arr.size()) o->arr[c.arg(2)] = c.arg(3); }
void RegisterNatives(Ctx& c) { c.ret(0); }
void MonitorOp(Ctx& c) { c.ret(0); }
void GetJavaVM(Ctx& c) { w32(c.arg(1), g_vm); c.ret(0); }
void GetObjectRefType(Ctx& c) { c.ret(1); }

// --- JavaVM
void VM_DestroyJavaVM(Ctx& c) { c.ret(0); }
void VM_AttachCurrentThread(Ctx& c) { if (c.arg(1)) w32(c.arg(1), g_env); c.ret(0); }
void VM_DetachCurrentThread(Ctx& c) { c.ret(0); }
void VM_GetEnv(Ctx& c) { if (c.arg(1)) w32(c.arg(1), g_env); c.ret(0); }

template <int... Is> void fill_calls(u32 table, std::integer_sequence<int, Is...>) {
    ((Is >= 34 && Is <= 143 && !(Is >= 94 && Is <= 113)
          ? (void)w32(table + Is * 4, cpu::make_thunk(&jni_call<Is>, "JNI.Call*Method"))
          : (void)0),
     ...);
}

void init_tables() {
    const int N = 233;
    u32 table = static_alloc(N * 4, 4);
    for (int i = 0; i < N; i++) w32(table + i * 4, 0);
    fill_calls(table, std::make_integer_sequence<int, 144>{});
    auto set = [&](int i, HleFn fn, const char* n) { w32(table + i * 4, cpu::make_thunk(fn, n)); };
    set(4, GetVersion, "JNI.GetVersion");
    set(6, FindClass, "JNI.FindClass");
    set(15, ExceptionOccurred, "JNI.ExceptionOccurred");
    set(16, ExceptionDescribe, "JNI.ExceptionDescribe");
    set(17, ExceptionClear, "JNI.ExceptionClear");
    set(19, PushLocalFrame, "JNI.PushLocalFrame");
    set(20, PopLocalFrame, "JNI.PopLocalFrame");
    set(21, NewGlobalRef, "JNI.NewGlobalRef");
    set(22, DeleteRef, "JNI.DeleteGlobalRef");
    set(23, DeleteRef, "JNI.DeleteLocalRef");
    set(24, IsSameObject, "JNI.IsSameObject");
    set(25, NewGlobalRef, "JNI.NewLocalRef");
    set(26, EnsureLocalCapacity, "JNI.EnsureLocalCapacity");
    set(28, jni_newobject<28>, "JNI.NewObject");
    set(29, jni_newobject<29>, "JNI.NewObjectV");
    set(30, jni_newobject<30>, "JNI.NewObjectA");
    set(31, GetObjectClass, "JNI.GetObjectClass");
    set(32, IsInstanceOf, "JNI.IsInstanceOf");
    set(33, GetMethodID, "JNI.GetMethodID");
    set(94, GetFieldID, "JNI.GetFieldID");
    for (int i = 95; i <= 103; i++) set(i, GetFieldZero, "JNI.Get*Field");
    for (int i = 104; i <= 112; i++) set(i, SetFieldNop, "JNI.Set*Field");
    set(113, GetStaticMethodID, "JNI.GetStaticMethodID");
    set(144, GetFieldID, "JNI.GetStaticFieldID");
    for (int i = 145; i <= 153; i++) set(i, GetFieldZero, "JNI.GetStatic*Field");
    for (int i = 154; i <= 162; i++) set(i, SetFieldNop, "JNI.SetStatic*Field");
    set(164, GetStringLength, "JNI.GetStringLength");
    set(167, NewStringUTF, "JNI.NewStringUTF");
    set(168, GetStringUTFLength, "JNI.GetStringUTFLength");
    set(169, GetStringUTFChars, "JNI.GetStringUTFChars");
    set(170, ReleaseStringUTFChars, "JNI.ReleaseStringUTFChars");
    set(171, GetArrayLength, "JNI.GetArrayLength");
    set(172, NewObjectArray, "JNI.NewObjectArray");
    set(173, GetObjectArrayElement, "JNI.GetObjectArrayElement");
    set(174, SetObjectArrayElement, "JNI.SetObjectArrayElement");
    set(215, RegisterNatives, "JNI.RegisterNatives");
    set(216, RegisterNatives, "JNI.UnregisterNatives");
    set(217, MonitorOp, "JNI.MonitorEnter");
    set(218, MonitorOp, "JNI.MonitorExit");
    set(219, GetJavaVM, "JNI.GetJavaVM");
    set(221, GetStringUTFRegion, "JNI.GetStringUTFRegion");
    set(226, NewGlobalRef, "JNI.NewWeakGlobalRef");
    set(227, DeleteRef, "JNI.DeleteWeakGlobalRef");
    set(228, ExceptionCheck, "JNI.ExceptionCheck");
    set(232, GetObjectRefType, "JNI.GetObjectRefType");
    for (int i = 0; i < N; i++)
        if (!r32(table + i * 4)) w32(table + i * 4, cpu::make_thunk(jni_unimpl, "JNI.unimplemented"));
    g_env = static_alloc(4, 4);
    w32(g_env, table);

    u32 vmt = static_alloc(8 * 4, 4);
    w32(vmt + 3 * 4, cpu::make_thunk(VM_DestroyJavaVM, "JavaVM.DestroyJavaVM"));
    w32(vmt + 4 * 4, cpu::make_thunk(VM_AttachCurrentThread, "JavaVM.AttachCurrentThread"));
    w32(vmt + 5 * 4, cpu::make_thunk(VM_DetachCurrentThread, "JavaVM.DetachCurrentThread"));
    w32(vmt + 6 * 4, cpu::make_thunk(VM_GetEnv, "JavaVM.GetEnv"));
    w32(vmt + 7 * 4, cpu::make_thunk(VM_AttachCurrentThread, "JavaVM.AttachCurrentThreadAsDaemon"));
    g_vm = static_alloc(4, 4);
    w32(g_vm, vmt);
    g_activity_obj = new_obj(JObj::Object, "com/glitchsoft/native_activity/HeloActivity");
}
}  // namespace

namespace jni {
void init_all() { init_tables(); }
u32 env() { return g_env; }
u32 vm() { return g_vm; }
u32 activity_object() { return g_activity_obj; }
void set_density(float d) { g_density = d; }
}
