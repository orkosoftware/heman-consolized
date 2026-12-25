// pthread emulation. Guest mutex/cond objects are keyed by their guest address.
#include "shared.h"
#include <thread>
#include <unordered_map>
#include <memory>
#include <atomic>
#include <chrono>

using namespace mem;

struct GMutex { std::recursive_mutex m; };
struct GCond { std::condition_variable_any cv; };
static std::mutex g_tbl_mtx;
static std::unordered_map<u32, std::unique_ptr<GMutex>> g_mutexes;
static std::unordered_map<u32, std::unique_ptr<GCond>> g_conds;

static GMutex* mtx(u32 a) {
    std::lock_guard<std::mutex> lk(g_tbl_mtx);
    auto& p = g_mutexes[a];
    if (!p) p = std::make_unique<GMutex>();
    return p.get();
}
static GCond* cnd(u32 a) {
    std::lock_guard<std::mutex> lk(g_tbl_mtx);
    auto& p = g_conds[a];
    if (!p) p = std::make_unique<GCond>();
    return p.get();
}

HLE(pthread_mutexattr_init) { if (c.arg(0)) w32(c.arg(0), 0); c.ret(0); }
HLE(pthread_mutexattr_destroy) { c.ret(0); }
HLE(pthread_mutexattr_settype) { if (c.arg(0)) w32(c.arg(0), c.arg(1)); c.ret(0); }
HLE(pthread_mutex_init) {
    {
        std::lock_guard<std::mutex> lk(g_tbl_mtx);
        g_mutexes[c.arg(0)] = std::make_unique<GMutex>();
    }
    c.ret(0);
}
HLE(pthread_mutex_destroy) {
    std::lock_guard<std::mutex> lk(g_tbl_mtx);
    g_mutexes.erase(c.arg(0));
    c.ret(0);
}
HLE(pthread_mutex_lock) { mtx(c.arg(0))->m.lock(); c.ret(0); }
HLE(pthread_mutex_unlock) { mtx(c.arg(0))->m.unlock(); c.ret(0); }

HLE(pthread_cond_init) {
    std::lock_guard<std::mutex> lk(g_tbl_mtx);
    g_conds[c.arg(0)] = std::make_unique<GCond>();
    c.ret(0);
}
HLE(pthread_cond_destroy) {
    std::lock_guard<std::mutex> lk(g_tbl_mtx);
    g_conds.erase(c.arg(0));
    c.ret(0);
}
HLE(pthread_cond_broadcast) { cnd(c.arg(0))->cv.notify_all(); c.ret(0); }
HLE(pthread_cond_wait) {
    GCond* cv = cnd(c.arg(0));
    GMutex* m = mtx(c.arg(1));
    cv->cv.wait(m->m);
    c.ret(0);
}

// ---------------------------------------------------------------- TLS keys
struct KeySlot { bool used; u32 dtor; };
static std::mutex g_key_mtx;
static std::vector<KeySlot> g_keys(128);
static thread_local std::unordered_map<u32, u32> t_tls;

HLE(pthread_key_create) {
    std::lock_guard<std::mutex> lk(g_key_mtx);
    for (u32 i = 1; i < g_keys.size(); i++)
        if (!g_keys[i].used) {
            g_keys[i] = {true, c.arg(1)};
            w32(c.arg(0), i);
            c.ret(0);
            return;
        }
    c.ret(11);
}
HLE(pthread_key_delete) {
    std::lock_guard<std::mutex> lk(g_key_mtx);
    if (c.arg(0) < g_keys.size()) g_keys[c.arg(0)].used = false;
    c.ret(0);
}
HLE(pthread_getspecific) {
    auto it = t_tls.find(c.arg(0));
    c.ret(it == t_tls.end() ? 0 : it->second);
}
HLE(pthread_setspecific) { t_tls[c.arg(0)] = c.arg(1); c.ret(0); }

HLE(pthread_once) {
    u32 ctl = c.arg(0);
    static std::recursive_mutex once_m;
    std::lock_guard<std::recursive_mutex> lk(once_m);
    if (r32(ctl) == 0) {
        w32(ctl, 1);
        cpu::call(c.arg(1), {});
    }
    c.ret(0);
}

// ---------------------------------------------------------------- threads
// attr layout (bionic 32-bit): flags, stack_base, stack_size, guard_size, sched_policy, sched_priority
struct GThread { std::thread th; u32 result = 0; bool detached = false; };
static std::mutex g_threads_mtx;
static std::unordered_map<u32, std::shared_ptr<GThread>> g_threads;
static std::atomic<u32> g_next_handle{0x1000};

HLE(pthread_attr_init) {
    u32 a = c.arg(0);
    memset(ptr(a), 0, 24);
    w32(a + 8, 1024 * 1024);
    c.ret(0);
}
HLE(pthread_attr_destroy) { c.ret(0); }
HLE(pthread_attr_setdetachstate) { w32(c.arg(0), c.arg(1)); c.ret(0); }
HLE(pthread_attr_setstacksize) { w32(c.arg(0) + 8, c.arg(1)); c.ret(0); }

HLE(pthread_create) {
    u32 out = c.arg(0), attr = c.arg(1), fn = c.arg(2), arg = c.arg(3);
    u32 stack = attr ? std::max<u32>(r32(attr + 8), 256 * 1024) : 1024 * 1024;
    bool detached = attr && (r32(attr) & 1);
    u32 handle = g_next_handle++;
    auto t = std::make_shared<GThread>();
    t->detached = detached;
    {
        std::lock_guard<std::mutex> lk(g_threads_mtx);
        g_threads[handle] = t;
    }
    if (g_verbose) log_info("pthread_create %x -> %s", handle, cpu::symbolize(fn).c_str());
    std::thread th([t, fn, arg, stack, handle] {
        cpu::attach_thread("guest", stack);
        t->result = cpu::call(fn, {arg});
        cpu::detach_thread();
        if (g_verbose) log_info("thread %x exited", handle);
    });
    if (detached) th.detach();
    else t->th = std::move(th);
    w32(out, handle);
    c.ret(0);
}
HLE(pthread_join) {
    std::shared_ptr<GThread> t;
    {
        std::lock_guard<std::mutex> lk(g_threads_mtx);
        auto it = g_threads.find(c.arg(0));
        if (it == g_threads.end()) { c.ret(3); return; }
        t = it->second;
        g_threads.erase(it);
    }
    if (t->th.joinable()) t->th.join();
    if (c.arg(1)) w32(c.arg(1), t->result);
    c.ret(0);
}
