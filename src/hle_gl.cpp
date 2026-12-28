// EGL + OpenGL ES 1.1 -> host OpenGL (compatibility profile on desktop, real GLES1 on Android).
#include "shared.h"
#include "settings.h"
#include <atomic>
#include <algorithm>
#include <cmath>
#include "button_art.h"
#include "quit_art.h"
#include "ui_text.h"
#include "controls.h"
#include <set>
#include <vector>
#include <string>

using namespace mem;

#ifndef APIENTRY
#ifdef _WIN32
#define APIENTRY __stdcall
#else
#define APIENTRY
#endif
#endif

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef float GLfloat;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef ptrdiff_t GLsizeiptr;

#define GL_FUNCS(X)                                                                 \
    X(void, glActiveTexture, (GLenum))                                              \
    X(void, glBindBuffer, (GLenum, GLuint))                                         \
    X(void, glBindTexture, (GLenum, GLuint))                                        \
    X(void, glBlendFunc, (GLenum, GLenum))                                          \
    X(void, glBufferData, (GLenum, GLsizeiptr, const void*, GLenum))                \
    X(void, glClear, (GLbitfield))                                                  \
    X(void, glClearColor, (GLfloat, GLfloat, GLfloat, GLfloat))                     \
    X(void, glClientActiveTexture, (GLenum))                                        \
    X(void, glColor4f, (GLfloat, GLfloat, GLfloat, GLfloat))                        \
    X(void, glColorPointer, (GLint, GLenum, GLsizei, const void*))                  \
    X(void, glDeleteBuffers, (GLsizei, const GLuint*))                              \
    X(void, glDeleteTextures, (GLsizei, const GLuint*))                             \
    X(void, glDepthFunc, (GLenum))                                                  \
    X(void, glDepthMask, (GLboolean))                                               \
    X(void, glDisable, (GLenum))                                                    \
    X(void, glDisableClientState, (GLenum))                                         \
    X(void, glDrawArrays, (GLenum, GLint, GLsizei))                                 \
    X(void, glDrawElements, (GLenum, GLsizei, GLenum, const void*))                 \
    X(void, glEnable, (GLenum))                                                     \
    X(void, glEnableClientState, (GLenum))                                          \
    X(void, glFrontFace, (GLenum))                                                  \
    X(void, glGenBuffers, (GLsizei, GLuint*))                                       \
    X(void, glGenTextures, (GLsizei, GLuint*))                                      \
    X(GLenum, glGetError, ())                                                       \
    X(void, glGetFloatv, (GLenum, GLfloat*))                                        \
    X(void, glGetIntegerv, (GLenum, GLint*))                                        \
    X(const unsigned char*, glGetString, (GLenum))                                  \
    X(void, glGetTexEnviv, (GLenum, GLenum, GLint*))                                \
    X(void, glHint, (GLenum, GLenum))                                               \
    X(void, glLineWidth, (GLfloat))                                                 \
    X(void, glLoadIdentity, ())                                                     \
    X(void, glLoadMatrixf, (const GLfloat*))                                        \
    X(void, glMatrixMode, (GLenum))                                                 \
    X(void, glMultMatrixf, (const GLfloat*))                                        \
    X(void, glPointSize, (GLfloat))                                                 \
    X(void, glPolygonOffset, (GLfloat, GLfloat))                                    \
    X(void, glPopMatrix, ())                                                        \
    X(void, glPushMatrix, ())                                                       \
    X(void, glRotatef, (GLfloat, GLfloat, GLfloat, GLfloat))                        \
    X(void, glScalef, (GLfloat, GLfloat, GLfloat))                                  \
    X(void, glScissor, (GLint, GLint, GLsizei, GLsizei))                            \
    X(void, glTexCoordPointer, (GLint, GLenum, GLsizei, const void*))               \
    X(void, glTexEnvf, (GLenum, GLenum, GLfloat))                                   \
    X(void, glTexEnvfv, (GLenum, GLenum, const GLfloat*))                           \
    X(void, glTexEnvi, (GLenum, GLenum, GLint))                                     \
    X(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*)) \
    X(void, glTexParameterf, (GLenum, GLenum, GLfloat))                             \
    X(void, glTexParameteri, (GLenum, GLenum, GLint))                               \
    X(void, glTranslatef, (GLfloat, GLfloat, GLfloat))                              \
    X(void, glVertexPointer, (GLint, GLenum, GLsizei, const void*))                 \
    X(void, glViewport, (GLint, GLint, GLsizei, GLsizei))                           \
    X(void, glGenerateMipmap, (GLenum))

#ifdef HEMAN_MOBILE
#define FBO_SUFFIX "OES"
#else
#define FBO_SUFFIX ""
#endif
#define FBO_FUNCS(X)                                                               \
    X(void, glBindFramebuffer, (GLenum, GLuint))                                   \
    X(void, glBindRenderbuffer, (GLenum, GLuint))                                  \
    X(GLenum, glCheckFramebufferStatus, (GLenum))                                  \
    X(void, glDeleteFramebuffers, (GLsizei, const GLuint*))                        \
    X(void, glFramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint))           \
    X(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))       \
    X(void, glGenFramebuffers, (GLsizei, GLuint*))                                 \
    X(void, glGenRenderbuffers, (GLsizei, GLuint*))                                \
    X(void, glRenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei))

#define DECL(ret, name, args) static ret(APIENTRY* p_##name) args;
GL_FUNCS(DECL)
FBO_FUNCS(DECL)
#undef DECL

static std::atomic<bool> g_loaded{false};
struct GlTrace { const char* name; u32 a[5]; u32 tid; };
static GlTrace g_trace[64];
static std::atomic<u32> g_trace_n{0};
static inline void trace(const char* n, Ctx& c) {
    u32 i = g_trace_n++ & 63;
    g_trace[i] = {n, {c.r(0), c.r(1), c.r(2), c.r(3), c.arg(4)}, cpu::current_tid()};
}
void gl_dump_trace() {
    u32 n = g_trace_n;
    for (u32 k = n > 64 ? n - 64 : 0; k < n; k++) {
        auto& t = g_trace[k & 63];
        log_info("  gl[%u] t%u %s(%x, %x, %x, %x, %x) arr=%u elem=%u", k, t.tid, t.name, t.a[0], t.a[1], t.a[2], t.a[3], t.a[4], 0, 0);
    }
}
static void load_gl() {
    if (g_loaded) return;
#define LOAD(ret, name, args) p_##name = (ret(APIENTRY*) args)platform::gl_proc(#name);
    GL_FUNCS(LOAD)
#undef LOAD
#define LOADF(ret, name, args) p_##name = (ret(APIENTRY*) args)platform::gl_proc(#name FBO_SUFFIX); \
    if (!p_##name) p_##name = (ret(APIENTRY*) args)platform::gl_proc(#name "EXT");
    FBO_FUNCS(LOADF)
#undef LOADF
#ifdef HEMAN_MOBILE
    p_glGenerateMipmap = (decltype(p_glGenerateMipmap))platform::gl_proc("glGenerateMipmapOES");
#endif
    g_loaded = true;
    log_info("GL: %s / %s / %s", p_glGetString(0x1F00), p_glGetString(0x1F01), p_glGetString(0x1F02));
}

static GLuint g_array_buffer = 0, g_element_buffer = 0;
// client array tracking (safety net: never let the driver dereference a null client pointer)
struct ArrState {
    bool enabled = false; bool null_ptr = true;
    GLint size = 0; GLenum type = 0; GLsizei stride = 0; const void* ptr = nullptr; GLuint buffer = 0;  // as last set
    void set(GLint sz, GLenum t, GLsizei st, const void* p, GLuint buf, u32 raw) { null_ptr = !buf && !raw; size = sz; type = t; stride = st; ptr = p; buffer = buf; }
};
static ArrState g_vtx, g_col, g_tex[4];
static int g_client_unit = 0;
static ArrState* arr_for(GLenum cap) {
    switch (cap) {
    case 0x8074: return &g_vtx;                 // VERTEX_ARRAY
    case 0x8076: return &g_col;                 // COLOR_ARRAY
    case 0x8078: return &g_tex[g_client_unit];  // TEXTURE_COORD_ARRAY
    }
    return nullptr;
}
// GLES drivers ignore enabled-but-unset arrays on units with texturing off; desktop drivers fetch them.
// Temporarily disable any enabled client array whose pointer is null for the duration of a draw.
struct ArrayFix {
    int disabled[6]; int n = 0;
    ArrayFix() {
        if (g_vtx.enabled && g_vtx.null_ptr) { p_glDisableClientState(0x8074); disabled[n++] = -1; }
        if (g_col.enabled && g_col.null_ptr) { p_glDisableClientState(0x8076); disabled[n++] = -2; }
        for (int u = 0; u < 4; u++)
            if (g_tex[u].enabled && g_tex[u].null_ptr) {
                p_glClientActiveTexture(0x84C0 + u);
                p_glDisableClientState(0x8078);
                disabled[n++] = u;
            }
        if (n) p_glClientActiveTexture(0x84C0 + g_client_unit);
    }
    ~ArrayFix() {
        for (int i = 0; i < n; i++) {
            int d = disabled[i];
            if (d == -1) p_glEnableClientState(0x8074);
            else if (d == -2) p_glEnableClientState(0x8076);
            else { p_glClientActiveTexture(0x84C0 + d); p_glEnableClientState(0x8078); }
        }
        if (n) p_glClientActiveTexture(0x84C0 + g_client_unit);
    }
};
static bool vertex_ok() { return !(g_vtx.enabled && g_vtx.null_ptr) && g_vtx.enabled; }
static void game_bind_fbo(GLenum target, GLuint f);
static void after_make_current();
static GLint map_fbo_query(GLint v);
static const void* gptr(u32 a, bool bound) { return bound ? (const void*)(uintptr_t)a : (a ? ptr(a) : nullptr); }

// ---------------------------------------------------------------- EGL
HLE(eglGetDisplay) { c.ret(1); }
HLE(eglInitialize) { if (c.arg(1)) w32(c.arg(1), 1); if (c.arg(2)) w32(c.arg(2), 4); c.ret(1); }
HLE(eglTerminate) { c.ret(1); }
HLE(eglGetError) { c.ret(0x3000); }
HLE(eglChooseConfig) {
    if (c.arg(2) && c.arg(3) > 0) w32(c.arg(2), 1);
    if (c.arg(4)) w32(c.arg(4), 1);
    c.ret(1);
}
HLE(eglGetConfigAttrib) {
    u32 v = 0;
    switch (c.arg(2)) {
    case 0x3020: v = 32; break;                                    // BUFFER_SIZE
    case 0x3021: case 0x3022: case 0x3023: case 0x3024: v = 8; break;
    case 0x3025: v = 24; break;                                    // DEPTH
    case 0x3026: v = 8; break;                                     // STENCIL
    case 0x302E: v = 1; break;                                     // NATIVE_VISUAL_ID (RGBA_8888)
    case 0x3028: v = 1; break;                                     // CONFIG_ID
    case 0x3033: v = 4; break;                                     // SURFACE_TYPE window
    case 0x3040: v = 1; break;                                     // RENDERABLE_TYPE ES1
    }
    if (c.arg(3)) w32(c.arg(3), v);
    c.ret(1);
}
HLE(eglCreateWindowSurface) { c.ret(2); }
HLE(eglCreateContext) { c.ret(3); }
HLE(eglDestroySurface) { c.ret(1); }
HLE(eglDestroyContext) { c.ret(1); }
HLE(eglMakeCurrent) {
    bool cur = c.arg(3) != 0;
    platform::gl_make_current(cur);
    if (cur) {
        load_gl();
        after_make_current();
    }
    c.ret(1);
}
HLE(eglQuerySurface) {
    int w, h;
    platform::get_render_size(&w, &h);
    u32 attr = c.arg(2), out = c.arg(3);
    if (attr == 0x3057) w32(out, (u32)w);
    else if (attr == 0x3056) w32(out, (u32)h);
    else w32(out, 0);
    c.ret(1);
}
HLE(eglSwapBuffers) {
    gamepad::on_frame();
    platform::gl_swap();
    platform::after_frame();
    c.ret(1);
}

// ---------------------------------------------------------------- GLES 1.1
#define F(i) c.farg(i)
#define I(i) (GLint)c.arg(i)
#define U(i) (GLuint)c.arg(i)
HLE(glActiveTexture) { trace("glActiveTexture", c); if (!g_loaded) { c.ret(0); return; } p_glActiveTexture(U(0)); }
HLE(glBindBuffer) { trace("glBindBuffer", c); if (!g_loaded) { c.ret(0); return; }
    if (U(0) == 0x8892) g_array_buffer = U(1);
    else if (U(0) == 0x8893) g_element_buffer = U(1);
    p_glBindBuffer(U(0), U(1));
}
HLE(glBindTexture) { trace("glBindTexture", c); if (!g_loaded) { c.ret(0); return; } p_glBindTexture(U(0), U(1)); }
HLE(glBlendFunc) { trace("glBlendFunc", c); if (!g_loaded) { c.ret(0); return; } p_glBlendFunc(U(0), U(1)); }
HLE(glBufferData) { trace("glBufferData", c); if (!g_loaded) { c.ret(0); return; } p_glBufferData(U(0), (GLsizeiptr)c.arg(1), c.arg(2) ? ptr(c.arg(2)) : nullptr, U(3)); }
HLE(glClear) { trace("glClear", c); if (!g_loaded) { c.ret(0); return; } p_glClear(U(0)); }
HLE(glClearColor) { trace("glClearColor", c); if (!g_loaded) { c.ret(0); return; } p_glClearColor(F(0), F(1), F(2), F(3)); }
HLE(glClientActiveTexture) { trace("glClientActiveTexture", c); if (!g_loaded) { c.ret(0); return; } g_client_unit = (U(0) - 0x84C0) & 3; p_glClientActiveTexture(U(0)); }
HLE(glColor4f) { trace("glColor4f", c); if (!g_loaded) { c.ret(0); return; } p_glColor4f(F(0), F(1), F(2), F(3)); }
HLE(glColorPointer) { trace("glColorPointer", c); if (!g_loaded) { c.ret(0); return; } g_col.set(I(0), U(1), I(2), gptr(c.arg(3), g_array_buffer), g_array_buffer, c.arg(3)); p_glColorPointer(I(0), U(1), I(2), gptr(c.arg(3), g_array_buffer)); }
HLE(glTexCoordPointer) { trace("glTexCoordPointer", c); if (!g_loaded) { c.ret(0); return; } g_tex[g_client_unit].set(I(0), U(1), I(2), gptr(c.arg(3), g_array_buffer), g_array_buffer, c.arg(3)); p_glTexCoordPointer(I(0), U(1), I(2), gptr(c.arg(3), g_array_buffer)); }
HLE(glVertexPointer) { trace("glVertexPointer", c); if (!g_loaded) { c.ret(0); return; } g_vtx.set(I(0), U(1), I(2), gptr(c.arg(3), g_array_buffer), g_array_buffer, c.arg(3)); p_glVertexPointer(I(0), U(1), I(2), gptr(c.arg(3), g_array_buffer)); }
HLE(glDeleteBuffers) {
    if (!g_loaded) { c.ret(0); return; }
    for (GLint i = 0; i < I(0); i++) {
        GLuint b = mem::r32(c.arg(1) + i * 4);
        if (b && b == g_array_buffer) g_array_buffer = 0;
        if (b && b == g_element_buffer) g_element_buffer = 0;
    }
    p_glDeleteBuffers(I(0), p<GLuint>(c.arg(1)));
}
static void forget_texture(GLuint id);
HLE(glDeleteTextures) { trace("glDeleteTextures", c); if (!g_loaded) { c.ret(0); return; }
    for (int i = 0; i < I(0); i++) forget_texture(p<GLuint>(c.arg(1))[i]);
    p_glDeleteTextures(I(0), p<GLuint>(c.arg(1))); }
HLE(glDepthFunc) { trace("glDepthFunc", c); if (!g_loaded) { c.ret(0); return; } p_glDepthFunc(U(0)); }
HLE(glDepthMask) { trace("glDepthMask", c); if (!g_loaded) { c.ret(0); return; } p_glDepthMask((GLboolean)c.arg(0)); }
HLE(glDisable) { trace("glDisable", c); if (!g_loaded) { c.ret(0); return; } p_glDisable(U(0)); }
HLE(glEnable) { trace("glEnable", c); if (!g_loaded) { c.ret(0); return; } p_glEnable(U(0)); }
HLE(glDisableClientState) { trace("glDisableClientState", c); if (!g_loaded) { c.ret(0); return; } if (auto* a = arr_for(U(0))) a->enabled = false; p_glDisableClientState(U(0)); }
HLE(glEnableClientState) { trace("glEnableClientState", c); if (!g_loaded) { c.ret(0); return; } if (auto* a = arr_for(U(0))) a->enabled = true; p_glEnableClientState(U(0)); }
HLE(glDrawArrays) { trace("glDrawArrays", c); if (!g_loaded) { c.ret(0); return; } if (!vertex_ok()) return; ArrayFix fix; p_glDrawArrays(U(0), I(1), I(2)); }
HLE(glDrawElements) { trace("glDrawElements", c); if (!g_loaded) { c.ret(0); return; } if (!vertex_ok()) return; ArrayFix fix; if (!g_element_buffer && !c.arg(3)) return; p_glDrawElements(U(0), I(1), U(2), gptr(c.arg(3), g_element_buffer)); }
HLE(glFrontFace) { trace("glFrontFace", c); if (!g_loaded) { c.ret(0); return; } p_glFrontFace(U(0)); }
HLE(glGenBuffers) { trace("glGenBuffers", c); if (!g_loaded) { c.ret(0); return; } p_glGenBuffers(I(0), p<GLuint>(c.arg(1))); }
HLE(glGenTextures) { trace("glGenTextures", c); if (!g_loaded) { c.ret(0); return; } p_glGenTextures(I(0), p<GLuint>(c.arg(1))); }
HLE(glGetError) { trace("glGetError", c); if (!g_loaded) { c.ret(0); return; } c.ret(p_glGetError()); }
HLE(glGetFloatv) { trace("glGetFloatv", c); if (!g_loaded) { c.ret(0); return; } p_glGetFloatv(U(0), p<GLfloat>(c.arg(1))); }
HLE(glGetIntegerv) { trace("glGetIntegerv", c); if (!g_loaded) { c.ret(0); return; }
    GLint tmp[16] = {};
    p_glGetIntegerv(U(0), tmp);
    if (U(0) == 0x0D33 && tmp[0] > 4096) tmp[0] = 4096;  // MAX_TEXTURE_SIZE
    if (U(0) == 0x8CA6) tmp[0] = map_fbo_query(tmp[0]);  // FRAMEBUFFER_BINDING
    int n = 1;
    switch (U(0)) {
    case 0x0BA2: case 0x0C10: n = 4; break;  // VIEWPORT, SCISSOR_BOX
    case 0x0D3A: n = 2; break;               // MAX_VIEWPORT_DIMS
    }
    memcpy(ptr(c.arg(1)), tmp, n * 4);
}
HLE(glGetString) { trace("glGetString", c); if (!g_loaded) { c.ret(0); return; }
    static u32 vendor = static_str("Qualcomm");
    static u32 renderer = static_str("Adreno (TM) 320");
    static u32 version = static_str("OpenGL ES-CM 1.1");
    static u32 ext = static_str("GL_OES_framebuffer_object GL_OES_rgb8_rgba8 GL_OES_depth24 GL_OES_packed_depth_stencil "
                                "GL_OES_texture_npot GL_OES_blend_subtract GL_OES_element_index_uint");
    switch (U(0)) {
    case 0x1F00: c.ret(vendor); break;
    case 0x1F01: c.ret(renderer); break;
    case 0x1F02: c.ret(version); break;
    case 0x1F03: c.ret(ext); break;
    default: c.ret(0);
    }
}
HLE(glGetTexEnviv) { trace("glGetTexEnviv", c); if (!g_loaded) { c.ret(0); return; } p_glGetTexEnviv(U(0), U(1), p<GLint>(c.arg(2))); }
HLE(glHint) { trace("glHint", c); if (!g_loaded) { c.ret(0); return; } p_glHint(U(0), U(1)); }
HLE(glLineWidth) { trace("glLineWidth", c); if (!g_loaded) { c.ret(0); return; } p_glLineWidth(F(0)); }
HLE(glLoadIdentity) { trace("glLoadIdentity", c); if (!g_loaded) { c.ret(0); return; } p_glLoadIdentity(); }
HLE(glLoadMatrixf) { trace("glLoadMatrixf", c); if (!g_loaded) { c.ret(0); return; } p_glLoadMatrixf(p<GLfloat>(c.arg(0))); }
HLE(glMatrixMode) { trace("glMatrixMode", c); if (!g_loaded) { c.ret(0); return; } p_glMatrixMode(U(0)); }
HLE(glMultMatrixf) { trace("glMultMatrixf", c); if (!g_loaded) { c.ret(0); return; } p_glMultMatrixf(p<GLfloat>(c.arg(0))); }
HLE(glPointSize) { trace("glPointSize", c); if (!g_loaded) { c.ret(0); return; } p_glPointSize(F(0)); }
HLE(glPolygonOffset) { trace("glPolygonOffset", c); if (!g_loaded) { c.ret(0); return; } p_glPolygonOffset(F(0), F(1)); }
HLE(glPopMatrix) { trace("glPopMatrix", c); if (!g_loaded) { c.ret(0); return; } p_glPopMatrix(); }
HLE(glPushMatrix) { trace("glPushMatrix", c); if (!g_loaded) { c.ret(0); return; } p_glPushMatrix(); }
HLE(glRotatef) { trace("glRotatef", c); if (!g_loaded) { c.ret(0); return; } p_glRotatef(F(0), F(1), F(2), F(3)); }
HLE(glScalef) { trace("glScalef", c); if (!g_loaded) { c.ret(0); return; } p_glScalef(F(0), F(1), F(2)); }
HLE(glScissor) { trace("glScissor", c); if (!g_loaded) { c.ret(0); return; } p_glScissor(I(0), I(1), I(2), I(3)); }
HLE(glTexEnvf) { trace("glTexEnvf", c); if (!g_loaded) { c.ret(0); return; } p_glTexEnvf(U(0), U(1), F(2)); }
HLE(glTexEnvfv) { trace("glTexEnvfv", c); if (!g_loaded) { c.ret(0); return; } p_glTexEnvfv(U(0), U(1), p<GLfloat>(c.arg(2))); }
HLE(glTexEnvi) { trace("glTexEnvi", c); if (!g_loaded) { c.ret(0); return; } p_glTexEnvi(U(0), U(1), I(2)); }

static void apply_filter_override(GLenum target, GLenum pname, GLint& v) {
    if (!settings::get().smooth_textures) return;
    if (pname == 0x2800 && v == 0x2600) v = 0x2601;                 // MAG NEAREST -> LINEAR
    if (pname == 0x2801 && v == 0x2600) v = 0x2601;                 // MIN NEAREST -> LINEAR
    (void)target;
}
#ifdef HEMAN_IOS
// Apple's OpenGL ES 1.1 shows a texture whose size is not a power of two only when it neither repeats nor has smaller copies.
static std::set<GLuint> g_odd_tex;
static GLuint bound_texture() { GLint t = 0; p_glGetIntegerv(0x8069, &t); return (GLuint)t; }
static void fit_odd(GLenum target, GLenum name, GLint& v) {
    if (target != 0x0DE1 || !g_odd_tex.count(bound_texture())) return;
    if (name == 0x2802 || name == 0x2803) v = 0x812F;
    if (name == 0x2801 && v >= 0x2700) v = v & 1 ? 0x2601 : 0x2600;
}
static void note_size(GLsizei w, GLsizei h) {
    GLuint t = bound_texture();
    if (!((w & (w - 1)) | (h & (h - 1)))) { g_odd_tex.erase(t); return; }
    g_odd_tex.insert(t);
    p_glTexParameteri(0x0DE1, 0x2802, 0x812F);
    p_glTexParameteri(0x0DE1, 0x2803, 0x812F);
    p_glTexParameteri(0x0DE1, 0x2801, 0x2601);
}
#else
static void fit_odd(GLenum, GLenum, GLint&) {}
static void note_size(GLsizei, GLsizei) {}
#endif
HLE(glTexParameteri) { trace("glTexParameteri", c); if (!g_loaded) { c.ret(0); return; }
    GLint v = I(2);
    apply_filter_override(U(0), U(1), v);
    fit_odd(U(0), U(1), v);
    p_glTexParameteri(U(0), U(1), v);
}
HLE(glTexParameterf) { trace("glTexParameterf", c); if (!g_loaded) { c.ret(0); return; }
    GLint v = (GLint)F(2);
    if (U(1) >= 0x2800 && U(1) <= 0x2803) {
        apply_filter_override(U(0), U(1), v);
        fit_odd(U(0), U(1), v);
        p_glTexParameteri(U(0), U(1), v);
    } else {
        p_glTexParameterf(U(0), U(1), F(2));
    }
}
// ---- font atlases whose touch icons show the bound buttons (texpatch). Their GL textures are remembered when the
// game uploads them, so a change on the Controls screen can repaint them in place.
struct FontTex { GLuint id; std::string host; bool premul; int w, h; };  // w, h: the picture (the texture may be bigger)
static std::vector<FontTex> g_font_tex;
static void forget_texture(GLuint id) {
    std::erase_if(g_font_tex, [id](const FontTex& f) { return f.id == id; });
}
static void note_font_upload(int w, int h, GLenum fmt, GLenum type, const unsigned char* data) {
    if (fmt != 0x1908 || type != 0x1401) return;  // RGBA / UNSIGNED_BYTE only
    for (const std::string& host : texpatch::font_files()) {
        std::vector<unsigned char> img;
        int iw = 0, ih = 0;
        if (!texpatch::image_size(host, iw, ih) || iw > w || ih > h || w > iw * 2 || h > ih * 2) continue;
        // the game pads pictures to power-of-two textures, picture in the top-left corner
        if (!texpatch::font_image(host, img, iw, ih) || iw > w || ih > h || w > iw * 2 || h > ih * 2) continue;
        // straight or premultiplied alpha? compare the opaque-ish pixels
        int straight = 0, premul = 0, n = 0;
        for (size_t i = 0; i < img.size() && n < 4000; i += 4 * 7) {
            int a = img[i + 3];
            if (a < 40) continue;
            n++;
            bool s1 = true, s2 = true;
            for (int k = 0; k < 4; k++) {
                size_t px = i / 4, x = px % iw, y = px / iw;
                int v = data[(y * w + x) * 4 + k];
                int sv = img[i + k], pv = k == 3 ? a : (img[i + k] * a + 127) / 255;
                s1 &= std::abs(v - sv) <= 2;
                s2 &= std::abs(v - pv) <= 2;
            }
            straight += s1; premul += s2;
        }
        if (n < 20 || (straight < n * 9 / 10 && premul < n * 9 / 10)) continue;
        GLint id = 0;
        p_glGetIntegerv(0x8069, &id);  // GL_TEXTURE_BINDING_2D
        forget_texture((GLuint)id);
        g_font_tex.push_back({(GLuint)id, host, premul > straight, iw, ih});
        log_info("font atlas %s -> texture %d (%s alpha)", host.c_str(), id, premul > straight ? "premultiplied" : "straight");
        return;
    }
}
static void refresh_font_textures() {
    static auto sub = (void(APIENTRY*)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*))
        platform::gl_proc("glTexSubImage2D");
    if (!sub) return;
    GLint prev = 0;
    p_glGetIntegerv(0x8069, &prev);
    for (const FontTex& f : g_font_tex) {
        std::vector<unsigned char> img;
        int w = 0, h = 0;
        if (!texpatch::font_image(f.host, img, w, h) || w != f.w || h != f.h) continue;
        if (f.premul)
            for (size_t i = 0; i < img.size(); i += 4)
                for (int k = 0; k < 3; k++) img[i + k] = (unsigned char)((img[i + k] * img[i + 3] + 127) / 255);
        p_glBindTexture(0x0DE1, f.id);
        sub(0x0DE1, 0, 0, 0, w, h, 0x1908, 0x1401, img.data());
    }
    p_glBindTexture(0x0DE1, (GLuint)prev);
    log_info("repainted %d font atlases", (int)g_font_tex.size());
}

HLE(glTexImage2D) { trace("glTexImage2D", c); if (!g_loaded) { c.ret(0); return; }
    // (target, level, internalformat, w, h, border, format, type, pixels)
    GLenum target = U(0);
    GLint level = I(1), ifmt = I(2);
    GLsizei w = I(3), h = I(4);
    GLenum fmt = U(6), type = U(7);
    u32 px = c.arg(8);
#ifndef HEMAN_MOBILE
    // GLES unsized formats are valid on desktop compat profiles; BGRA ext not used by this game.
#endif
    p_glTexImage2D(target, level, ifmt, w, h, I(5), fmt, type, px ? ptr(px) : nullptr);
    if (target == 0x0DE1 && level == 0) note_size(w, h);
    if (target == 0x0DE1 && level == 0 && px) note_font_upload(w, h, fmt, type, (const unsigned char*)ptr(px));
}
HLE(glTranslatef) { trace("glTranslatef", c); if (!g_loaded) { c.ret(0); return; } p_glTranslatef(F(0), F(1), F(2)); }
HLE(glViewport) { trace("glViewport", c); if (!g_loaded) { c.ret(0); return; } p_glViewport(I(0), I(1), I(2), I(3)); }

HLE(glBindFramebufferOES) { trace("glBindFramebufferOES", c); if (!g_loaded) { c.ret(0); return; }
    game_bind_fbo(U(0), U(1));
}
HLE(glBindRenderbufferOES) { trace("glBindRenderbufferOES", c); if (!g_loaded) { c.ret(0); return; } p_glBindRenderbuffer(U(0), U(1)); }
HLE(glCheckFramebufferStatusOES) { trace("glCheckFramebufferStatusOES", c); if (!g_loaded) { c.ret(0); return; } c.ret(p_glCheckFramebufferStatus(U(0))); }
HLE(glDeleteFramebuffersOES) { trace("glDeleteFramebuffersOES", c); if (!g_loaded) { c.ret(0); return; } p_glDeleteFramebuffers(I(0), p<GLuint>(c.arg(1))); }
HLE(glFramebufferRenderbufferOES) { trace("glFramebufferRenderbufferOES", c); if (!g_loaded) { c.ret(0); return; } p_glFramebufferRenderbuffer(U(0), U(1), U(2), U(3)); }
HLE(glFramebufferTexture2DOES) { trace("glFramebufferTexture2DOES", c); if (!g_loaded) { c.ret(0); return; } p_glFramebufferTexture2D(U(0), U(1), U(2), U(3), I(4)); }
HLE(glGenFramebuffersOES) { trace("glGenFramebuffersOES", c); if (!g_loaded) { c.ret(0); return; } p_glGenFramebuffers(I(0), p<GLuint>(c.arg(1))); }
HLE(glGenRenderbuffersOES) { trace("glGenRenderbuffersOES", c); if (!g_loaded) { c.ret(0); return; } p_glGenRenderbuffers(I(0), p<GLuint>(c.arg(1))); }
HLE(glRenderbufferStorageOES) { trace("glRenderbufferStorageOES", c); if (!g_loaded) { c.ret(0); return; }
    GLenum f = U(1);
#ifndef HEMAN_MOBILE
    if (f == 0x8D62) f = 0x8051;      // RGB565_OES -> RGB8
    if (f == 0x88F0) f = 0x88F0;      // DEPTH24_STENCIL8 same
#endif
    p_glRenderbufferStorage(U(0), f, I(2), I(3));
}

// ---------------------------------------------------------------- presentation
// The game renders into an offscreen framebuffer of fixed size; on swap it is drawn (filtered, aspect-preserving)
// to the window: a blit on desktop, a textured quad on OpenGL ES 1.1 (Android).
#ifdef HEMAN_MOBILE
#include "gles_overlay.h"
#define OV_COLOR ov::color
#define GEN_MIPMAP "glGenerateMipmapOES"
#else
#define OV_COLOR p_glColor4f
#define GEN_MIPMAP "glGenerateMipmap"
#endif
#include <SDL3/SDL.h>
static SDL_Window* g_win = nullptr;
static int g_rw = 1280, g_rh = 720;
#ifdef HEMAN_IOS
// On iOS the screen is a framebuffer of SDL's own, not number 0, and its renderbuffer must be bound when it is shown.
static GLuint window_fbo() { return (GLuint)SDL_GetNumberProperty(SDL_GetWindowProperties(g_win), SDL_PROP_WINDOW_UIKIT_OPENGL_FRAMEBUFFER_NUMBER, 0); }
static GLuint window_rbo() { return (GLuint)SDL_GetNumberProperty(SDL_GetWindowProperties(g_win), SDL_PROP_WINDOW_UIKIT_OPENGL_RENDERBUFFER_NUMBER, 0); }
#else
static GLuint window_fbo() { return 0; }
#endif
// One of the port's own pictures into the bound texture, with smaller copies when genMip is there.
static void own_picture(int w, int h, const unsigned char* rgba, void(APIENTRY* genMip)(GLenum)) {
#ifdef HEMAN_IOS
    // Apple's OpenGL ES 1.1 makes the smaller copies only for sizes that are powers of two: enlarge to the next one
    int W = 1, H = 1;
    while (W < w) W *= 2;
    while (H < h) H *= 2;
    std::vector<unsigned char> big((size_t)W * H * 4);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            float sx = std::clamp((x + 0.5f) * w / W - 0.5f, 0.0f, w - 1.0f), sy = std::clamp((y + 0.5f) * h / H - 0.5f, 0.0f, h - 1.0f);
            int x0 = (int)sx, y0 = (int)sy, x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
            float fx = sx - x0, fy = sy - y0;
            for (int k = 0; k < 4; k++) {
                auto at = [&](int i, int j) { return (float)rgba[((size_t)j * w + i) * 4 + k]; };
                big[((size_t)y * W + x) * 4 + k] = (unsigned char)((at(x0, y0) * (1 - fx) + at(x1, y0) * fx) * (1 - fy) + (at(x0, y1) * (1 - fx) + at(x1, y1) * fx) * fy + 0.5f);
            }
        }
    p_glTexImage2D(0x0DE1, 0, 0x1908, W, H, 0, 0x1908, 0x1401, big.data());
#else
    p_glTexImage2D(0x0DE1, 0, 0x1908, w, h, 0, 0x1908, 0x1401, rgba);
#endif
    if (genMip) genMip(0x0DE1);
}
static GLuint g_fbo = 0, g_fbo_color = 0, g_fbo_depth = 0;
static GLuint g_game_fbo = 0;  // what the game believes is bound (0 = "window")
static void(APIENTRY* p_glBlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
static GLboolean(APIENTRY* p_glIsEnabled)(GLenum);

void present::init(SDL_Window* w, int* rw, int* rh) {
    g_win = w;
    int pw, ph;
    SDL_GetWindowSizeInPixels(w, &pw, &ph);
#ifdef HEMAN_MOBILE
    if (pw < ph) ph = pw * 9 / 16;  // an upright split-screen window: a landscape picture inside it
#endif
    // the game fits its 16:9 layout to the width, so on a wider screen (most phones) the bottom would be cut off:
    // keep the picture 16:9 there, with bars at the sides
    if (pw * 9 > ph * 16) pw = ph * 16 / 9;
    float s = settings::get().render_scale;
    g_rw = std::max(320, (int)(pw * s));
    g_rh = std::max(240, (int)(ph * s));
    *rw = g_rw;
    *rh = g_rh;
}
static void ensure_fbo() {
    if (g_fbo) return;
#ifndef HEMAN_MOBILE
    if (!p_glGenFramebuffers || !p_glFramebufferTexture2D || !p_glRenderbufferStorage)
        fatal("This PC's graphics driver is too old for the game (no framebuffer objects).\nInstall the newest driver from the maker of the graphics card.");
    p_glBlitFramebuffer = (decltype(p_glBlitFramebuffer))platform::gl_proc("glBlitFramebuffer");
    if (!p_glBlitFramebuffer) p_glBlitFramebuffer = (decltype(p_glBlitFramebuffer))platform::gl_proc("glBlitFramebufferEXT");
    if (getenv("HEMAN_NO_BLIT")) p_glBlitFramebuffer = nullptr;
    if (!p_glBlitFramebuffer) log_info("GL: no blit in this driver, drawing the picture as a texture");
#endif
    p_glIsEnabled = (decltype(p_glIsEnabled))platform::gl_proc("glIsEnabled");
    p_glGenFramebuffers(1, &g_fbo);
    p_glGenRenderbuffers(1, &g_fbo_color);
    p_glGenRenderbuffers(1, &g_fbo_depth);
#ifdef HEMAN_MOBILE
    GLint prev = 0;
    p_glGetIntegerv(0x8069, &prev);
    p_glGenTextures(1, &g_fbo_color);
    p_glBindTexture(0x0DE1, g_fbo_color);
    p_glTexImage2D(0x0DE1, 0, 0x1908, g_rw, g_rh, 0, 0x1908, 0x1401, nullptr);
    p_glTexParameteri(0x0DE1, 0x2801, 0x2601); p_glTexParameteri(0x0DE1, 0x2800, 0x2601);
    p_glTexParameteri(0x0DE1, 0x2802, 0x812F); p_glTexParameteri(0x0DE1, 0x2803, 0x812F);
    p_glBindTexture(0x0DE1, (GLuint)prev);
#else
    if (!p_glBlitFramebuffer) {
        GLint prev = 0;
        p_glGetIntegerv(0x8069, &prev);
        p_glGenTextures(1, &g_fbo_color);
        p_glBindTexture(0x0DE1, g_fbo_color);
        ((void(APIENTRY*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*))platform::gl_proc("glTexImage2D"))(
            0x0DE1, 0, 0x8058, g_rw, g_rh, 0, 0x1908, 0x1401, nullptr);
        p_glTexParameteri(0x0DE1, 0x2801, 0x2601); p_glTexParameteri(0x0DE1, 0x2800, 0x2601);
        p_glTexParameteri(0x0DE1, 0x2802, 0x812F); p_glTexParameteri(0x0DE1, 0x2803, 0x812F);
        p_glBindTexture(0x0DE1, (GLuint)prev);
    } else {
        p_glBindRenderbuffer(0x8D41, g_fbo_color);
        p_glRenderbufferStorage(0x8D41, 0x8058 /*RGBA8*/, g_rw, g_rh);
    }
#endif
    p_glBindRenderbuffer(0x8D41, g_fbo_depth);
    p_glRenderbufferStorage(0x8D41, 0x88F0 /*DEPTH24_STENCIL8*/, g_rw, g_rh);
    p_glBindRenderbuffer(0x8D41, 0);
    p_glBindFramebuffer(0x8D40, g_fbo);
#ifdef HEMAN_MOBILE
    p_glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, g_fbo_color, 0);
#else
    if (!p_glBlitFramebuffer) p_glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, g_fbo_color, 0);
    else p_glFramebufferRenderbuffer(0x8D40, 0x8CE0, 0x8D41, g_fbo_color);
#endif
    p_glFramebufferRenderbuffer(0x8D40, 0x8D00, 0x8D41, g_fbo_depth);
    p_glFramebufferRenderbuffer(0x8D40, 0x8D20, 0x8D41, g_fbo_depth);
    GLenum st = p_glCheckFramebufferStatus(0x8D40);
    if (st != 0x8CD5) log_info("main FBO incomplete: %x", st);
}
static GLuint real_fbo(GLuint game) { return game == 0 ? g_fbo : game; }
static void letterbox(int ww, int wh, int* x, int* y, int* w, int* h) {
    float sx = (float)ww / g_rw, sy = (float)wh / g_rh;
    float s = std::min(sx, sy);
    *w = (int)(g_rw * s + 0.5f);
    *h = (int)(g_rh * s + 0.5f);
    *x = (ww - *w) / 2;
    *y = (wh - *h) / 2;
}
#ifndef HEMAN_MOBILE
// For drivers that cannot copy between framebuffers: the finished picture as a textured rectangle.
static void draw_picture(int ww, int wh, int x, int y, int w, int h, bool smooth) {
    using V = void(APIENTRY*)();
    static auto pushA = (void(APIENTRY*)(GLbitfield))platform::gl_proc("glPushAttrib");
    static auto popA = (V)platform::gl_proc("glPopAttrib");
    static auto ortho = (void(APIENTRY*)(double, double, double, double, double, double))platform::gl_proc("glOrtho");
    static auto begin = (void(APIENTRY*)(GLenum))platform::gl_proc("glBegin");
    static auto end = (V)platform::gl_proc("glEnd");
    static auto uv = (void(APIENTRY*)(float, float))platform::gl_proc("glTexCoord2f");
    static auto vtx = (void(APIENTRY*)(float, float))platform::gl_proc("glVertex2f");
    static auto env = (void(APIENTRY*)(GLenum, GLenum, GLint))platform::gl_proc("glTexEnvi");
    static auto unit = (void(APIENTRY*)(GLenum))platform::gl_proc("glActiveTexture");
    pushA(0xFFFFF);
    if (unit) unit(0x84C0);
    p_glViewport(0, 0, ww, wh);
    for (GLenum off : {0x0C11, 0x0BE2, 0x0BC0, 0x0B71, 0x0B90, 0x0B44, 0x0B50, 0x0B60}) p_glDisable(off);
    p_glMatrixMode(0x1701); p_glPushMatrix(); p_glLoadIdentity();
    ortho(0, ww, 0, wh, -1, 1);
    p_glMatrixMode(0x1702); p_glPushMatrix(); p_glLoadIdentity();
    p_glMatrixMode(0x1700); p_glPushMatrix(); p_glLoadIdentity();
    p_glEnable(0x0DE1);
    p_glBindTexture(0x0DE1, g_fbo_color);
    p_glTexParameteri(0x0DE1, 0x2800, smooth ? 0x2601 : 0x2600); p_glTexParameteri(0x0DE1, 0x2801, smooth ? 0x2601 : 0x2600);
    env(0x2300, 0x2200, 0x1E01);  // the texture as it is
    begin(0x0007);
    uv(0, 0); vtx((float)x, (float)y); uv(1, 0); vtx((float)(x + w), (float)y);
    uv(1, 1); vtx((float)(x + w), (float)(y + h)); uv(0, 1); vtx((float)x, (float)(y + h));
    end();
    p_glMatrixMode(0x1700); p_glPopMatrix();
    p_glMatrixMode(0x1702); p_glPopMatrix();
    p_glMatrixMode(0x1701); p_glPopMatrix();
    popA();
}
#endif
std::vector<int> g_shot_frames;
int g_shot_every = 0;
static int g_frame = 0;
static s64 g_fps_t0 = 0;
static void save_bmp(const std::string& path, int w, int h, const std::vector<u8>& rgba) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return;
    u32 rowsz = w * 3, pad = (4 - rowsz % 4) % 4, size = 54 + (rowsz + pad) * h;
    u8 hdr[54] = {'B', 'M'};
    memcpy(hdr + 2, &size, 4); u32 off = 54; memcpy(hdr + 10, &off, 4); u32 hs = 40; memcpy(hdr + 14, &hs, 4);
    memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4); u16 planes = 1, bpp = 24; memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
    fwrite(hdr, 1, 54, f);
    std::vector<u8> row(rowsz + pad);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) { const u8* p = &rgba[(y * w + x) * 4]; row[x * 3] = p[2]; row[x * 3 + 1] = p[1]; row[x * 3 + 2] = p[0]; }
        fwrite(row.data(), 1, row.size(), f);
    }
    fclose(f);
}
// Controller focus highlight, drawn on the window after the game image is composed.
// The Controls screen (controls.cpp), in UI units (ow x oh) placed at (bx, by) with scale (sx, sy).
using GlV = void(APIENTRY*)();
using GlVU = void(APIENTRY*)(GLuint);
using GlVtx = void(APIENTRY*)(float, float);
static void draw_controls(const controls::View& cv, float bx, float by, float sx, float sy, float ow, float oh,
                          GlVU begin, GlV end, GlVtx vtx) {
#ifdef HEMAN_MOBILE
    const auto texCoord = ov::texcoord;
#else
    static auto texCoord = (void(APIENTRY*)(float, float))platform::gl_proc("glTexCoord2f");
#endif
    static auto genMip = (void(APIENTRY*)(GLenum))platform::gl_proc(GEN_MIPMAP);
    static GLuint text_tex[ui_text::COUNT], pill_all[glyphs::STYLES][glyphs::COUNT], round_all[glyphs::STYLES][glyphs::COUNT];
    const int style = bindings::style();
    GLuint *pill_tex = pill_all[style], *round_tex = round_all[style];
    auto make = [&](GLuint& t, int w, int h, const unsigned char* rgba) {
        p_glGenTextures(1, &t);
        p_glBindTexture(0x0DE1, t);
        p_glTexParameteri(0x0DE1, 0x2801, genMip ? 0x2703 : 0x2601);
        p_glTexParameteri(0x0DE1, 0x2800, 0x2601);
        p_glTexParameteri(0x0DE1, 0x2802, 0x812F); p_glTexParameteri(0x0DE1, 0x2803, 0x812F);
        own_picture(w, h, rgba, genMip);
    };
    if (!text_tex[0]) {
        for (int i = 0; i < ui_text::COUNT; i++) {
            const auto& m = ui_text::MASKS[i];
            std::vector<unsigned char> px(size_t(m.w) * m.h * 4);
            for (int j = 0; j < m.w * m.h; j++) { px[j * 4] = px[j * 4 + 1] = px[j * 4 + 2] = 255; px[j * 4 + 3] = m.a[j]; }
            make(text_tex[i], m.w, m.h, px.data());
        }
        for (int s = 0; s < glyphs::STYLES; s++)
            for (int i = 0; i < glyphs::COUNT; i++) {
                make(pill_all[s][i], glyphs::PILL_W, glyphs::PILL_H, glyphs::pill(s, i));
                make(round_all[s][i], glyphs::SIZE, glyphs::SIZE, glyphs::round(s, i));
            }
    }
    auto X = [&](float u) { return bx + u * sx; };
    auto Y = [&](float v) { return by + v * sy; };
    auto rect = [&](float x0, float y0, float x1, float y1, float r, float g, float b, float a) {
        p_glDisable(0x0DE1);
        OV_COLOR(r, g, b, a);
        begin(0x0007);
        vtx(X(x0), Y(y0)); vtx(X(x1), Y(y0)); vtx(X(x1), Y(y1)); vtx(X(x0), Y(y1));
        end();
    };
    auto frame = [&](float x0, float y0, float x1, float y1, float t, float r, float g, float b, float a) {
        rect(x0, y0, x1, y0 + t, r, g, b, a); rect(x0, y1 - t, x1, y1, r, g, b, a);
        rect(x0, y0, x0 + t, y1, r, g, b, a); rect(x1 - t, y0, x1, y1, r, g, b, a);
    };
    auto quad = [&](GLuint t, float x0, float y0, float x1, float y1, float r, float g, float b, float a) {
        p_glEnable(0x0DE1);
        p_glTexEnvi(0x2300, 0x2200, 0x2100);  // MODULATE
        p_glBindTexture(0x0DE1, t);
        OV_COLOR(r, g, b, a);
        begin(0x0007);
        texCoord(0, 0); vtx(X(x0), Y(y0)); texCoord(1, 0); vtx(X(x1), Y(y0));
        texCoord(1, 1); vtx(X(x1), Y(y1)); texCoord(0, 1); vtx(X(x0), Y(y1));
        end();
    };
    // text: h = height of the word's box (ascent + descent); align 0 left, 1 centre, 2 right; returns width
    auto text = [&](int id, float x, float ymid, float h, int align, float r, float g, float b, float a) {
        const auto& m = ui_text::MASKS[id];
        float w = h * m.w / m.h;
        float x0 = align == 0 ? x : align == 1 ? x - w / 2 : x - w;
        quad(text_tex[id], x0, ymid - h / 2, x0 + w, ymid + h / 2, r, g, b, a);
        return w;
    };
    float pulse = 0.6f + 0.4f * std::sin(platform::now_ns() / 1e9 * 6.0);
    rect(0, 0, ow, oh, 0, 0, 0, 0.62f);
    const float PW = 700, PH = 610;
    float px0 = (ow - PW) / 2, py0 = (oh - PH) / 2, px1 = px0 + PW, py1 = py0 + PH;
    std::vector<controls::HitRect> hits;
    auto hit = [&](int what, float x0, float y0, float x1, float y1) { hits.push_back({what, x0 / ow, y0 / oh, x1 / ow, y1 / oh}); };
    rect(px0, py0, px1, py1, 0.04f, 0.13f, 0.24f, 0.96f);
    frame(px0, py0, px1, py1, 4, 1.0f, 0.84f, 0.25f, 1);
    text(ui_text::TITLE, ow / 2, py0 + 40, 50, 1, 1.0f, 0.84f, 0.25f, 1);
    // tabs: LB [HE-MAN] [SHE-RA] RB
    {
        const float TW = 170, TH = 40, ty = py0 + 98;
        for (int t = 0; t < 2; t++) {
            float tx0 = ow / 2 + (t == 0 ? -TW - 6 : 6), tx1 = tx0 + TW;
            bool on = cv.tab == t;
            hit(t ? controls::HIT_SHE : controls::HIT_HE, t ? ow / 2 : tx0 - 90, ty - TH / 2 - 6, t ? tx1 + 90 : ow / 2, ty + TH / 2 + 6);  // with its LB / RB
            float r = t ? 1.0f : 1.0f, g = t ? 0.55f : 0.84f, b = t ? 0.82f : 0.25f;  // He-Man gold, She-Ra pink
            if (on) { rect(tx0, ty - TH / 2, tx1, ty + TH / 2, r, g, b, 0.22f); frame(tx0, ty - TH / 2, tx1, ty + TH / 2, 3, r, g, b, 1); }
            else frame(tx0, ty - TH / 2, tx1, ty + TH / 2, 2, 0.6f, 0.65f, 0.75f, 0.5f);
            text(t ? ui_text::TAB_SHE : ui_text::TAB_HE, (tx0 + tx1) / 2, ty, 26, 1, on ? r : 0.7f, on ? g : 0.72f, on ? b : 0.8f, on ? 1 : 0.7f);
        }
        float pw = 64, ph = pw * glyphs::PILL_H / glyphs::PILL_W;
        float lx = ow / 2 - TW - 6 - 14 - pw, rx = ow / 2 + TW + 6 + 14;
        quad(pill_tex[glyphs::LB], lx, ty - ph / 2, lx + pw, ty + ph / 2, 1, 1, 1, cv.tab == 0 ? 0.35f : 1);
        quad(pill_tex[glyphs::RB], rx, ty - ph / 2, rx + pw, ty + ph / 2, 1, 1, 1, cv.tab == 1 ? 0.35f : 1);
    }
    rect(px0 + 24, py0 + 126, px1 - 24, py0 + 129, 1.0f, 0.84f, 0.25f, 0.5f);
    // each row: the move's name and, under it, how to do it
    static const int name_he[bindings::ACTION_COUNT] = {ui_text::JUMP, ui_text::ATTACK, ui_text::AXE, ui_text::THUNDER,
                                                         ui_text::TORNADO, ui_text::SUMMON, ui_text::IHTP, ui_text::PAUSE};
    static const int name_she[bindings::ACTION_COUNT] = {ui_text::JUMP, ui_text::ATTACK, ui_text::SR_THRUST, ui_text::SR_DODGE,
                                                          ui_text::SR_WAVE, ui_text::SR_SWIFT, ui_text::SR_HONOR, ui_text::PAUSE};
    static const int hint_he[bindings::ACTION_COUNT] = {ui_text::H_JUMP, ui_text::H_ATTACK, ui_text::H_AXE, ui_text::H_THUNDER,
                                                         ui_text::H_TORNADO, ui_text::H_SUMMON, ui_text::H_IHTP, -1};
    static const int hint_she[bindings::ACTION_COUNT] = {ui_text::H_JUMP, ui_text::H_SR_ATTACK, ui_text::H_SR_THRUST, ui_text::H_SR_DODGE,
                                                          ui_text::H_SR_WAVE, ui_text::H_SUMMON, ui_text::H_SR_HONOR, -1};
    const int* name = cv.tab ? name_she : name_he;
    const int* hint = cv.tab ? hint_she : hint_he;
    const float RY = py0 + 135, RH = 43.5f;
    for (int a = 0; a < bindings::ACTION_COUNT; a++) {
        float y0 = RY + a * RH, y1 = y0 + RH - 5, ym = (y0 + y1) / 2;
        bool sel = a == cv.sel;
        hit(controls::HIT_ROW + a, px0 + 20, y0, px1 - 20, y0 + RH);
        if (cv.flash == a || cv.flash == -2) rect(px0 + 20, y0, px1 - 20, y1, 1.0f, 0.84f, 0.25f, 0.4f * cv.flash_t);
        if (sel) {
            rect(px0 + 20, y0, px1 - 20, y1, 1.0f, 0.84f, 0.25f, 0.16f);
            frame(px0 + 20, y0, px1 - 20, y1, 3, 1.0f, 0.84f, 0.25f, cv.waiting ? 1.0f : pulse);
        }
        if (hint[a] < 0) text(name[a], px0 + 40, ym, 28, 0, 1, 1, 1, 1);
        else {
            text(name[a], px0 + 40, ym - 8, 21, 0, 1, 1, 1, 1);
            text(hint[a], px0 + 40, ym + 10.5f, 14, 0, 0.72f, 0.78f, 0.88f, 1);
        }
        if (sel && cv.waiting) {
            text(ui_text::WAIT, px1 - 40, ym, 28, 2, 1.0f, 0.84f, 0.25f, pulse);
        } else {
            float pw = 68, ph = pw * glyphs::PILL_H / glyphs::PILL_W;
            quad(pill_tex[cv.bind[a]], px1 - 40 - pw, ym - ph / 2, px1 - 40, ym + ph / 2, 1, 1, 1, 1);
        }
    }
    // the last row: which controller's buttons to show
    {
        static const int value[2][bindings::STYLE_COUNT] = {{ui_text::V_AUTO_XBOX, ui_text::V_AUTO_PS, ui_text::V_AUTO_SWITCH},
                                                             {ui_text::V_XBOX, ui_text::V_PS, ui_text::V_SWITCH}};
        float y0 = RY + controls::TYPE_ROW * RH, y1 = y0 + RH - 5, ym = (y0 + y1) / 2;
        bool sel = cv.sel == controls::TYPE_ROW;
        if (sel) {
            rect(px0 + 20, y0, px1 - 20, y1, 1.0f, 0.84f, 0.25f, 0.16f);
            frame(px0 + 20, y0, px1 - 20, y1, 3, 1.0f, 0.84f, 0.25f, pulse);
        }
        text(ui_text::CTYPE, px0 + 40, ym - 8, 21, 0, 1, 1, 1, 1);
        text(ui_text::H_CTYPE, px0 + 40, ym + 10.5f, 14, 0, 0.72f, 0.78f, 0.88f, 1);
        float vx = px1 - 40, a = sel ? 1.0f : 0.45f;
        vx -= text(ui_text::ARROW_R, vx, ym, 28, 2, 1.0f, 0.84f, 0.25f, a) + 12;
        vx -= text(value[cv.type ? 1 : 0][style], vx, ym, 26, 2, 1, 1, 1, 1) + 12;
        text(ui_text::ARROW_L, vx, ym, 28, 2, 1.0f, 0.84f, 0.25f, a);
        hit(controls::HIT_PREV, vx - 50, y0, vx + 24, y0 + RH);
        hit(controls::HIT_NEXT, px0 + 20, y0, px1 - 20, y0 + RH);
    }
    // footer: A change, X defaults, B done
    float fy = py0 + PH - 62, gs = 38;
    struct Hint { int glyph, word; } hints[] = {{bindings::accept_button(), ui_text::CHANGE}, {glyphs::X, ui_text::DEFAULTS}, {bindings::back_button(), ui_text::DONE}};
    float total = 0;
    for (auto& h : hints) total += gs + 8 + 26.0f * ui_text::MASKS[h.word].w / ui_text::MASKS[h.word].h + 36;
    total -= 36;
    float x = ow / 2 - total / 2;
    for (auto& h : hints) {
        float hx = x - 18;
        quad(round_tex[h.glyph], x, fy - gs / 2, x + gs, fy + gs / 2, 1, 1, 1, cv.waiting ? 0.35f : 1);
        x += gs + 8;
        x += text(h.word, x, fy, 26, 0, 1, 1, 1, cv.waiting ? 0.35f : 1) + 36;
        hit(controls::HIT_CHANGE + int(&h - hints), hx, fy - 22, x - 18, fy + 28);
    }
    hit(controls::HIT_PANEL, px0, py0, px1, py1);
    controls::set_hits(std::move(hits));
    text(style == bindings::PLAYSTATION ? ui_text::NOTE_PS : ui_text::NOTE, ow / 2, py0 + PH - 22, 20, 1, 0.75f, 0.8f, 0.88f, 1);
}

static void draw_focus_overlay(int ww, int wh, int lx, int ly, int lw, int lh) {
    gamepad::HudGlyph hud[8];
    int nglyph = gamepad::hud_glyphs(hud, 8);
    {
        static int seen_gen = 0;
        int gen = controls::generation();
        if (gen != seen_gen) { seen_gen = gen; refresh_font_textures(); }
    }
    controls::View cv = controls::view();
    if (cv.open) nglyph = 0;
    if (!menu::g_focus_visible && !nglyph && !cv.open) return;
    static float ow = 0, oh = 0;
    if (!ow) {
        u32 fw = elf::sym("_ZN10DeviceInfo22getOrientedScreenWidthEv"), fh = elf::sym("_ZN10DeviceInfo23getOrientedScreenHeightEv");
        u32 a = fw ? cpu::call(fw, {}) : 0, b = fh ? cpu::call(fh, {}) : 0;
        memcpy(&ow, &a, 4); memcpy(&oh, &b, 4);
        if (ow <= 0 || oh <= 0) { ow = 1136; oh = 639; }
        log_info("UI space %.0fx%.0f", ow, oh);
    }
    using V = void(APIENTRY*)();
    using VU = void(APIENTRY*)(GLuint);
#ifdef HEMAN_MOBILE
    // the state is saved and restored around the whole final picture (present::swap)
    const auto begin = ov::begin; const auto end = ov::end; const auto vtx = ov::vertex;
    auto ortho = [](double l, double r, double b, double t, double n, double f) { ov::p_orthof((float)l, (float)r, (float)b, (float)t, (float)n, (float)f); };
    auto popClient = [] {}; auto popAttrib = [] {};
#else
    static auto pushAttrib = (VU)platform::gl_proc("glPushAttrib");
    static auto popAttrib = (V)platform::gl_proc("glPopAttrib");
    static auto pushClient = (VU)platform::gl_proc("glPushClientAttrib");
    static auto popClient = (V)platform::gl_proc("glPopClientAttrib");
    static auto ortho = (void(APIENTRY*)(double, double, double, double, double, double))platform::gl_proc("glOrtho");
    static auto begin = (VU)platform::gl_proc("glBegin");
    static auto end = (V)platform::gl_proc("glEnd");
    static auto vtx = (void(APIENTRY*)(float, float))platform::gl_proc("glVertex2f");
    static auto useProgram = (VU)platform::gl_proc("glUseProgram");
    if (!pushAttrib || !begin) return;
    pushAttrib(0x000FFFFF);
    pushClient(0xFFFFFFFF);
    if (useProgram) useProgram(0);
#endif
    p_glMatrixMode(0x1701); p_glPushMatrix(); p_glLoadIdentity();
    ortho(0, ww, wh, 0, -1, 1);
    p_glMatrixMode(0x1700); p_glPushMatrix(); p_glLoadIdentity();
    p_glMatrixMode(0x1702); p_glPushMatrix(); p_glLoadIdentity();
    p_glViewport(0, 0, ww, wh);
#ifndef HEMAN_MOBILE
    for (int u = 0; u < 4; u++) { p_glActiveTexture(0x84C0 + u); p_glDisable(0x0DE1); }
#endif
    p_glActiveTexture(0x84C0);
    p_glDisable(0x0B71); p_glDisable(0x0B44); p_glDisable(0x0BC0); p_glDisable(0x0C11); p_glDisable(0x0B50);
    p_glEnable(0x0BE2); p_glBlendFunc(0x0302, 0x0303);
    float sx = lw / ow, sy = lh / oh;
    if (nglyph) {
        // controller button glyphs on the HUD buttons (textures built once from button_art.h, mipmapped)
        // (index glyphs::COUNT: the title screen's Quit button art)
        static GLuint all[glyphs::STYLES][glyphs::COUNT + 1];
        const int style = bindings::style();
        GLuint* tex = all[style];
        static auto genMip = (void(APIENTRY*)(GLenum))platform::gl_proc(GEN_MIPMAP);
#ifdef HEMAN_MOBILE
        const auto texCoord = ov::texcoord;
#else
        static auto texCoord = (void(APIENTRY*)(float, float))platform::gl_proc("glTexCoord2f");
#endif
        if (!tex[0]) {
            p_glGenTextures(glyphs::COUNT + 1, tex);
            for (int i = 0; i <= glyphs::COUNT; i++) {
                p_glBindTexture(0x0DE1, tex[i]);
                p_glTexParameteri(0x0DE1, 0x2801, genMip ? 0x2703 : 0x2601);  // MIN: LINEAR_MIPMAP_LINEAR
                p_glTexParameteri(0x0DE1, 0x2800, 0x2601);
                p_glTexParameteri(0x0DE1, 0x2802, 0x812F); p_glTexParameteri(0x0DE1, 0x2803, 0x812F);
                own_picture(glyphs::SIZE, glyphs::SIZE, i < glyphs::COUNT ? glyphs::round(style, i) : quit_art::DATA, genMip);
            }
        }
        p_glEnable(0x0DE1);
        p_glTexEnvi(0x2300, 0x2200, 0x2100);  // GL_MODULATE
        for (int i = 0; i < nglyph; i++) {
            const auto& g = hud[i];
            float gx0 = lx + g.x * sx, gy0 = (wh - ly - lh) + g.y * sy, gx1 = gx0 + g.size * sx, gy1 = gy0 + g.size * sy;
            p_glBindTexture(0x0DE1, tex[g.glyph]);
            OV_COLOR(1, 1, 1, g.alpha);
            begin(0x0007);
            texCoord(0, 0); vtx(gx0, gy0); texCoord(1, 0); vtx(gx1, gy0);
            texCoord(1, 1); vtx(gx1, gy1); texCoord(0, 1); vtx(gx0, gy1);
            end();
        }
        p_glDisable(0x0DE1);
    }
    if (menu::g_focus_visible && !cv.open) {
    float x0 = lx + menu::g_focus_rect[0] * sx, y0 = (wh - ly - lh) + menu::g_focus_rect[1] * sy;
    float x1 = x0 + menu::g_focus_rect[2] * sx, y1 = y0 + menu::g_focus_rect[3] * sy;
    // the selection lights up: a soft, pulsing additive glow with no hard edge (rounded, almost oval), brightest
    // just inside its outline and fading out beyond it
    float pulse = 0.75f + 0.25f * std::sin(platform::now_ns() / 1e9 * 4.0);
    float u = std::max(1.0f, wh / 720.0f);  // pixels per 720p pixel
    float rad = std::min(x1 - x0, y1 - y0) * 0.45f;
    static auto shade = (void(APIENTRY*)(GLenum))platform::gl_proc("glShadeModel");
    if (shade) shade(0x1D01);  // GL_SMOOTH
    p_glBlendFunc(0x0302, 0x0001);  // additive: SRC_ALPHA, ONE
    // ring between the rounded outline grown by d0 and by d1, alpha a0 -> a1
    auto ring = [&](float d0, float d1, float a0, float a1) {
        begin(0x0005);  // GL_TRIANGLE_STRIP
        const float cx[4] = {x1 - rad, x0 + rad, x0 + rad, x1 - rad}, cy[4] = {y0 + rad, y0 + rad, y1 - rad, y1 - rad};
        for (int k = 0; k <= 4 * 10; k++) {
            int corner = (k / 10) % 4, step = k % 10;
            if (k == 4 * 10) { corner = 0; step = 0; }
            float ang = (corner * 90.0f + step * 90.0f / 10) * 3.14159265f / 180.0f;
            // corners go top-right, top-left, bottom-left, bottom-right; screen y grows downward
            float dx = std::cos(ang), dy = -std::sin(ang);
            OV_COLOR(1.0f, 0.88f, 0.5f, a0);
            vtx(cx[corner] + dx * (rad + d0), cy[corner] + dy * (rad + d0));
            OV_COLOR(1.0f, 0.88f, 0.5f, a1);
            vtx(cx[corner] + dx * (rad + d1), cy[corner] + dy * (rad + d1));
        }
        end();
    };
    // the core between the corner centres (the rings start at its edge)
    OV_COLOR(1.0f, 0.88f, 0.5f, 0.16f * pulse);
    begin(0x0007);
    vtx(x0 + rad, y0 + rad); vtx(x1 - rad, y0 + rad); vtx(x1 - rad, y1 - rad); vtx(x0 + rad, y1 - rad);
    end();
    ring(-rad, -rad * 0.4f, 0.16f * pulse, 0.22f * pulse);  // the middle brightens a little
    ring(-rad * 0.4f, 0, 0.22f * pulse, 0.55f * pulse);     // more towards the outline
    ring(0, 26 * u, 0.55f * pulse, 0);                     // and fades out past it
    p_glBlendFunc(0x0302, 0x0303);
    }
    if (cv.open) draw_controls(cv, lx, wh - ly - lh, sx, sy, ow, oh, begin, end, vtx);
    p_glMatrixMode(0x1702); p_glPopMatrix();
    p_glMatrixMode(0x1701); p_glPopMatrix();
    p_glMatrixMode(0x1700); p_glPopMatrix();
    popClient();
    popAttrib();
}

#ifndef HEMAN_MOBILE
// The state our own drawing changes, put back one by one: not every driver's glPopAttrib restores all of it.
struct StateKeeper {
    static constexpr GLenum CAPS[] = {0x0B71, 0x0B44, 0x0BC0, 0x0C11, 0x0B50, 0x0BE2, 0x0B60, 0x0B90};
    static constexpr int UNITS = 4;
    GLboolean caps[8], tex_on[UNITS];
    GLint unit, bind[UNITS], env[UNITS], src, dst, mode, view[4], shade;
    GLfloat color[4];
    void save() {
        p_glGetIntegerv(0x84E0, &unit);
        for (int i = 0; i < 8; i++) caps[i] = p_glIsEnabled(CAPS[i]);
        for (int u = 0; u < UNITS; u++) {
            p_glActiveTexture(0x84C0 + u);
            tex_on[u] = p_glIsEnabled(0x0DE1);
            p_glGetIntegerv(0x8069, &bind[u]);
            p_glGetTexEnviv(0x2300, 0x2200, &env[u]);
        }
        p_glActiveTexture((GLenum)unit);
        p_glGetIntegerv(0x0BE1, &src); p_glGetIntegerv(0x0BE0, &dst);
        p_glGetIntegerv(0x0BA0, &mode); p_glGetIntegerv(0x0BA2, view); p_glGetIntegerv(0x0B54, &shade);
        p_glGetFloatv(0x0B00, color);
    }
    void restore() {
        for (int i = 0; i < 8; i++) caps[i] ? p_glEnable(CAPS[i]) : p_glDisable(CAPS[i]);
        for (int u = 0; u < UNITS; u++) {
            p_glActiveTexture(0x84C0 + u);
            tex_on[u] ? p_glEnable(0x0DE1) : p_glDisable(0x0DE1);
            p_glBindTexture(0x0DE1, (GLuint)bind[u]);
            p_glTexEnvi(0x2300, 0x2200, env[u]);
        }
        p_glActiveTexture((GLenum)unit);
        p_glBlendFunc((GLenum)src, (GLenum)dst);
        p_glMatrixMode((GLenum)mode);
        p_glViewport(view[0], view[1], view[2], view[3]);
        static auto shadeModel = (void(APIENTRY*)(GLenum))platform::gl_proc("glShadeModel");
        if (shadeModel) shadeModel((GLenum)shade);
        p_glColor4f(color[0], color[1], color[2], color[3]);
    }
};
// For heman.log: is the game's own picture black, and what does the driver say?
static void gl_errors(const char* where) {
    static int said = 0;
    for (int i = 0; i < 8; i++) {
        GLenum e = p_glGetError();
        if (!e) return;
        if (said < 20) { said++; log_info("graphics error %x at frame %d (%s)", e, g_frame, where); }
    }
}
static void picture_check() {
    if (g_frame != 200 && g_frame != 900 && g_frame != 1300 && g_frame % 1800) return;
    static auto readpx = (void(APIENTRY*)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*))platform::gl_proc("glReadPixels");
    static int said = 0;
    if (!readpx || said++ >= 8) return;
    std::vector<u8> px((size_t)g_rw * g_rh * 4);
    p_glBindFramebuffer(0x8D40, g_fbo);
    GLenum st = p_glCheckFramebufferStatus(0x8D40);
    readpx(0, 0, g_rw, g_rh, 0x1908, 0x1401, px.data());
    size_t lit = 0, n = px.size() / 4;
    for (size_t i = 0; i < n; i++) lit += px[i * 4] + px[i * 4 + 1] + px[i * 4 + 2] > 24;
    GLint err_prog = 0, depth = 0, samples = 0;
    p_glGetIntegerv(0x8B8D, &err_prog); p_glGetIntegerv(0x0D56, &depth); p_glGetIntegerv(0x80A9, &samples);
    log_info("picture check: frame %d, %d%% drawn, buffer %x, game buffer %u, program %d, depth %d, samples %d", g_frame, (int)(lit * 100 / n), st, g_game_fbo, err_prog, depth, samples);
    if (lit * 100 / n < 2 && g_frame > 1000) {
        std::string s;
        for (GLenum cap : {0x0DE1, 0x0BE2, 0x0B71, 0x0BC0, 0x0C11, 0x0B44, 0x0B50, 0x0B60, 0x0B90, 0x8074, 0x8078, 0x8076, 0x8DB9, 0x8620}) {
            char b[24]; snprintf(b, sizeof b, " %x=%d", cap, p_glIsEnabled((GLenum)cap)); s += b;
        }
        GLint v[8] = {};
        p_glGetIntegerv(0x8894, &v[0]); p_glGetIntegerv(0x84E0, &v[1]); p_glGetIntegerv(0x84E1, &v[2]); p_glGetIntegerv(0x8069, &v[3]);
        GLint view[4], sci[4]; GLfloat col[4];
        p_glGetIntegerv(0x0BA2, view); p_glGetIntegerv(0x0C10, sci); p_glGetFloatv(0x0B00, col);
        log_info("  black:%s | buffer %d unit %x client %x texture %d | view %d,%d %dx%d scissor %d,%d %dx%d color %.2f %.2f %.2f %.2f", s.c_str(), v[0], v[1], v[2], v[3],
                 view[0], view[1], view[2], view[3], sci[0], sci[1], sci[2], sci[3], col[0], col[1], col[2], col[3]);
        gl_dump_trace();
    }
    gl_errors("check");
}
// Overlays (Discord, GeForce, Afterburner...) draw inside SwapWindow, in the game's own OpenGL context, and may leave
// something bound that the game never uses and so never puts back: its art would then not be drawn at all.
struct SwapGuard {
    using BindFn = void(APIENTRY*)(GLenum, GLuint);
    using UseFn = void(APIENTRY*)(GLuint);
    using UnitFn = void(APIENTRY*)(GLenum);
    BindFn bind = nullptr;
    UseFn vao = nullptr, prog = nullptr;
    UnitFn unit = nullptr, client = nullptr;
    GLint arr = 0, elem = 0, va = 0, pr = 0, un = 0x84C0, cl = 0x84C0, tex = 0;
    int test = 0;
    SwapGuard() {
        bind = (BindFn)platform::gl_proc("glBindBuffer");
        vao = (UseFn)platform::gl_proc("glBindVertexArray");
        prog = (UseFn)platform::gl_proc("glUseProgram");
        unit = (UnitFn)platform::gl_proc("glActiveTexture");
        client = (UnitFn)platform::gl_proc("glClientActiveTexture");
        if (const char* e = getenv("HEMAN_TEST_OVERLAY")) test = atoi(e);  // dev: 1-4 act like such an overlay; +10: unguarded
    }
    void before() {
        if (bind) { p_glGetIntegerv(0x8894, &arr); p_glGetIntegerv(0x8895, &elem); }
        if (vao) p_glGetIntegerv(0x85B5, &va);
        if (prog) p_glGetIntegerv(0x8B8D, &pr);
        if (unit) p_glGetIntegerv(0x84E0, &un);
        if (client) p_glGetIntegerv(0x84E1, &cl);
        p_glGetIntegerv(0x8069, &tex);
    }
    void after() {
        if (test) disturb();
        if (test > 10) return;
        if (static bool said = false; !said) {
            const GLint was[] = {arr, elem, va, pr, un, cl, tex};
            const GLenum names[] = {0x8894, 0x8895, 0x85B5, 0x8B8D, 0x84E0, 0x84E1, 0x8069};
            const bool have[] = {bind != nullptr, bind != nullptr, vao != nullptr, prog != nullptr, unit != nullptr, client != nullptr, true};
            for (int i = 0; i < 7; i++) {
                GLint v = was[i];
                if (have[i]) p_glGetIntegerv(names[i], &v);
                if (v != was[i]) { said = true; log_info("an overlay left the graphics changed (%x: %d, was %d); put back", names[i], v, was[i]); }
            }
        }
        if (vao) vao((GLuint)va);
        if (bind) { bind(0x8892, (GLuint)arr); bind(0x8893, (GLuint)elem); }
        if (prog) prog((GLuint)pr);
        if (unit) unit((GLenum)un);
        if (client) client((GLenum)cl);
        p_glBindTexture(0x0DE1, (GLuint)tex);
    }
    void disturb() {
        static GLuint buf = 0, va2 = 0;
        if (g_frame < 500) return;
        if (!buf) {
            ((void(APIENTRY*)(GLsizei, GLuint*))platform::gl_proc("glGenBuffers"))(1, &buf);
            ((void(APIENTRY*)(GLsizei, GLuint*))platform::gl_proc("glGenVertexArrays"))(1, &va2);
            bind(0x8892, buf);
            std::vector<char> zero(1 << 20);
            ((void(APIENTRY*)(GLenum, intptr_t, const void*, GLenum))platform::gl_proc("glBufferData"))(0x8892, 1 << 20, zero.data(), 0x88E4);
            bind(0x8892, 0);
        }
        switch (test % 10) {
        case 1: bind(0x8892, buf); break;
        case 2: vao(va2); break;
        case 3: unit(0x84C1); break;
        case 4: client(0x84C1); break;
        }
    }
};
#endif
void present::swap() {
    g_frame++;
    s64 now = platform::now_ns();
    if (!g_fps_t0) g_fps_t0 = now;
    if (g_frame % 300 == 0) { log_info("frame %d, %.1f fps", g_frame, 300.0 * 1e9 / (now - g_fps_t0)); g_fps_t0 = now; }
    int ww, wh;
    SDL_GetWindowSizeInPixels(g_win, &ww, &wh);
    int x, y, w, h;
    letterbox(ww, wh, &x, &y, &w, &h);
#ifdef HEMAN_MOBILE
    ov::save();
    p_glBindFramebuffer(0x8D40, window_fbo());
    p_glViewport(0, 0, ww, wh);
    GLfloat cc[4];
    p_glGetFloatv(0x0C22, cc);
    p_glClearColor(0, 0, 0, 1);
    p_glClear(0x4000);
    p_glClearColor(cc[0], cc[1], cc[2], cc[3]);
    ov::p_colorMask(1, 1, 1, 0);  // the screen stays opaque
    {
        p_glMatrixMode(0x1701); p_glPushMatrix(); p_glLoadIdentity();
        ov::p_orthof(0, (float)ww, 0, (float)wh, -1, 1);
        p_glMatrixMode(0x1700); p_glPushMatrix(); p_glLoadIdentity();
        p_glMatrixMode(0x1702); p_glPushMatrix(); p_glLoadIdentity();
        p_glEnable(0x0DE1);
        p_glBindTexture(0x0DE1, g_fbo_color);
        GLint filter = (w == g_rw && h == g_rh) || !settings::get().smooth_upscale ? 0x2600 : 0x2601;
        p_glTexParameteri(0x0DE1, 0x2800, filter); p_glTexParameteri(0x0DE1, 0x2801, filter);
        ov::color(1, 1, 1, 1);
        ov::begin(0x0007);
        ov::texcoord(0, 0); ov::vertex((float)x, (float)y); ov::texcoord(1, 0); ov::vertex((float)(x + w), (float)y);
        ov::texcoord(1, 1); ov::vertex((float)(x + w), (float)(y + h)); ov::texcoord(0, 1); ov::vertex((float)x, (float)(y + h));
        ov::end();
        p_glDisable(0x0DE1);
        p_glMatrixMode(0x1702); p_glPopMatrix();
        p_glMatrixMode(0x1701); p_glPopMatrix();
        p_glMatrixMode(0x1700); p_glPopMatrix();
    }
#else
    gl_errors("game");
    picture_check();
    GLboolean sc = p_glIsEnabled(0x0C11);
    if (sc) p_glDisable(0x0C11);
    if (p_glBlitFramebuffer) {
        p_glBindFramebuffer(0x8CA8, g_fbo);   // READ
        p_glBindFramebuffer(0x8CA9, 0);       // DRAW
    } else p_glBindFramebuffer(0x8D40, 0);
    GLfloat cc[4];
    p_glGetFloatv(0x0C22, cc);
    p_glClearColor(0, 0, 0, 1);
    p_glClear(0x4000);
    p_glClearColor(cc[0], cc[1], cc[2], cc[3]);
    bool same = (w == g_rw && h == g_rh);
    if (!p_glBlitFramebuffer) draw_picture(ww, wh, x, y, w, h, !same && settings::get().smooth_upscale);
    else p_glBlitFramebuffer(0, 0, g_rw, g_rh, x, y, x + w, y + h, 0x4000,
                             same || !settings::get().smooth_upscale ? 0x2600 : 0x2601);
#endif
#ifdef HEMAN_MOBILE
    draw_focus_overlay(ww, wh, x, y, w, h);
#else
    gl_errors("picture to window");
    static StateKeeper keep;
    keep.save();
    gl_errors("state");
    draw_focus_overlay(ww, wh, x, y, w, h);
    keep.restore();
    gl_errors("prompts");
#endif
    if ((g_shot_every && g_frame % g_shot_every == 0) || std::find(g_shot_frames.begin(), g_shot_frames.end(), g_frame) != g_shot_frames.end()) {
        static auto readpx = (void(APIENTRY*)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*))platform::gl_proc("glReadPixels");
        std::vector<u8> px((size_t)ww * wh * 4);
#ifndef HEMAN_MOBILE
        p_glBindFramebuffer(p_glBlitFramebuffer ? 0x8CA8 : 0x8D40, 0);
#endif
        readpx(0, 0, ww, wh, 0x1908, 0x1401, px.data());
        std::string path = g_save_dir + "shot_" + std::to_string(g_frame) + ".bmp";
        save_bmp(path, ww, wh, px);
        log_info("screenshot %s", path.c_str());
    }
#ifdef HEMAN_IOS
    GLint rbo = 0;
    p_glGetIntegerv(0x8CA7 /*RENDERBUFFER_BINDING*/, &rbo);
    p_glBindRenderbuffer(0x8D41, window_rbo());
#endif
#ifndef HEMAN_MOBILE
    static SwapGuard guard;
    guard.before();
#endif
    SDL_GL_SwapWindow(g_win);
#ifndef HEMAN_MOBILE
    guard.after();
#endif
#ifdef HEMAN_IOS
    p_glBindRenderbuffer(0x8D41, (GLuint)rbo);
#endif
    // --promo: grab the composited window (title bar included) a few frames after the requested one
    static std::vector<int> pending;
    if (platform::promo()) {
        if (std::find(g_shot_frames.begin(), g_shot_frames.end(), g_frame) != g_shot_frames.end()) pending.push_back(g_frame + 4);
        for (size_t i = 0; i < pending.size(); i++)
            if (pending[i] == g_frame) platform::capture_window(g_save_dir + "promo_" + std::to_string(g_frame - 4) + ".bmp");
    }
    p_glBindFramebuffer(0x8D40, real_fbo(g_game_fbo));
#ifdef HEMAN_MOBILE
    ov::p_colorMask(1, 1, 1, 1);
    ov::restore();
#else
    if (sc) p_glEnable(0x0C11);
#endif
}
void present::window_to_render(float wx, float wy, float* rx, float* ry) {
    int ww, wh, lw, lh;
    SDL_GetWindowSizeInPixels(g_win, &ww, &wh);
    SDL_GetWindowSize(g_win, &lw, &lh);
    float px = wx * ww / std::max(1, lw), py = wy * wh / std::max(1, lh);
    int x, y, w, h;
    letterbox(ww, wh, &x, &y, &w, &h);
    *rx = (px - x) * g_rw / std::max(1, w);
    *ry = (py - y) * g_rh / std::max(1, h);
}
#ifdef HEMAN_IOS
bool present::self_test() {
    load_gl();
    ensure_fbo();
    p_glBindFramebuffer(0x8D40, g_fbo);
    bool ok = p_glCheckFramebufferStatus(0x8D40) == 0x8CD5;
    for (int i = 0; i < 90; i++) {
        p_glClearColor(0.1f, 0.5f, 0.3f, 1);
        p_glClear(0x4000);
        present::swap();
    }
    p_glBindFramebuffer(0x8D40, g_fbo);
    unsigned char px[4] = {};
    ((void(*)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*))platform::gl_proc("glReadPixels"))(g_rw / 2, g_rh / 2, 1, 1, 0x1908, 0x1401, px);
    GLenum err = p_glGetError();
    log_info("self-test: picture %dx%d, framebuffer %s, middle %d,%d,%d, error %x", g_rw, g_rh, ok ? "ok" : "incomplete", px[0], px[1], px[2], err);
    return ok && !err && px[1] > 110 && px[1] < 145;
}
#endif
static void game_bind_fbo(GLenum target, GLuint f) {
    ensure_fbo();
    g_game_fbo = f;
    p_glBindFramebuffer(target, real_fbo(f));
}
static void after_make_current() { ensure_fbo(); p_glBindFramebuffer(0x8D40, real_fbo(g_game_fbo)); }
static GLint map_fbo_query(GLint v) { return (GLuint)v == g_fbo ? 0 : v; }
