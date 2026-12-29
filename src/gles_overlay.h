// Included by hle_gl.cpp. OpenGL ES 1.1 has no glBegin/glEnd, glOrtho or attribute stack, so the port's own drawing
// (button glyphs, highlight, Controls screen, final picture) goes through these instead. Windows uses them too: it
// keeps to the same calls the game makes, as an Intel driver went black for good after the attribute stack version.
#pragma once
namespace ov {
struct Vert { float x, y, u, v; unsigned char c[4]; };
static std::vector<Vert> g_verts;
static GLenum g_mode;
static Vert g_cur{};
static void color(float r, float g, float b, float a) {
    auto q = [](float f) { return (unsigned char)(std::clamp(f, 0.0f, 1.0f) * 255.0f + 0.5f); };
    g_cur.c[0] = q(r); g_cur.c[1] = q(g); g_cur.c[2] = q(b); g_cur.c[3] = q(a);
}
static void begin(GLenum mode) { g_mode = mode; g_verts.clear(); }
static void texcoord(float u, float v) { g_cur.u = u; g_cur.v = v; }
static void vertex(float x, float y) { g_cur.x = x; g_cur.y = y; g_verts.push_back(g_cur); }
static void end() {
    if (g_verts.empty()) return;
    p_glVertexPointer(2, 0x1406, sizeof(Vert), &g_verts[0].x);
    p_glTexCoordPointer(2, 0x1406, sizeof(Vert), &g_verts[0].u);
    p_glColorPointer(4, 0x1401, sizeof(Vert), &g_verts[0].c[0]);
    if (g_mode == 0x0007)  // GL_QUADS
        for (size_t i = 0; i + 4 <= g_verts.size(); i += 4) p_glDrawArrays(0x0006 /*TRIANGLE_FAN*/, (GLint)i, 4);
    else
        p_glDrawArrays(g_mode, 0, (GLsizei)g_verts.size());
}

static GLboolean(APIENTRY* p_isEnabled)(GLenum);
static void(APIENTRY* p_colorMask)(GLboolean, GLboolean, GLboolean, GLboolean);
static void(APIENTRY* p_shadeModel)(GLenum);
static void(APIENTRY* p_orthof)(GLfloat, GLfloat, GLfloat, GLfloat, GLfloat, GLfloat);

#ifndef HEMAN_MOBILE
static void APIENTRY desktop_orthof(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f) {  // desktop OpenGL has only glOrtho
    const GLfloat m[16] = {2 / (r - l), 0, 0, 0, 0, 2 / (t - b), 0, 0, 0, 0, -2 / (f - n), 0,
                           -(r + l) / (r - l), -(t + b) / (t - b), -(f + n) / (f - n), 1};
    p_glMultMatrixf(m);
}
#endif

struct State {
    static constexpr GLenum CAPS[] = {0x0B71 /*DEPTH_TEST*/, 0x0B44 /*CULL_FACE*/, 0x0BC0 /*ALPHA_TEST*/, 0x0C11 /*SCISSOR*/,
                                      0x0B50 /*LIGHTING*/, 0x0BE2 /*BLEND*/, 0x0B60 /*FOG*/, 0x0B90 /*STENCIL*/};
    bool cap[8];
    bool tex2d[4];
    int units = 0;
    GLint active, bound, env, matrix, view[4], src, dst, shade;
    GLfloat col[4];
};
static State g_st;
static void restore_array(const ArrState& a, GLenum cap, void (*set)(const ArrState&)) {
    if (a.size) { p_glBindBuffer(0x8892, a.buffer); set(a); }
    if (a.enabled) p_glEnableClientState(cap); else p_glDisableClientState(cap);
}
static void save() {
    State& s = g_st;
    if (!p_isEnabled) {
        p_isEnabled = (decltype(p_isEnabled))platform::gl_proc("glIsEnabled");
        p_colorMask = (decltype(p_colorMask))platform::gl_proc("glColorMask");
        p_shadeModel = (decltype(p_shadeModel))platform::gl_proc("glShadeModel");
#ifdef HEMAN_MOBILE
        p_orthof = (decltype(p_orthof))platform::gl_proc("glOrthof");
#else
        p_orthof = desktop_orthof;
#endif
    }
    if (!s.units) { GLint n = 2; p_glGetIntegerv(0x84E2 /*MAX_TEXTURE_UNITS*/, &n); s.units = std::clamp(n, 1, 4); }
    for (int i = 0; i < 8; i++) { s.cap[i] = p_isEnabled(State::CAPS[i]); if (s.cap[i]) p_glDisable(State::CAPS[i]); }
    p_glGetIntegerv(0x84E0, &s.active);
    p_glGetIntegerv(0x0BA0, &s.matrix);
    p_glGetIntegerv(0x0BA2, s.view);
    p_glGetIntegerv(0x0BE1, &s.src);
    p_glGetIntegerv(0x0BE0, &s.dst);
    p_glGetIntegerv(0x0B54, &s.shade);
    p_glGetFloatv(0x0B00, s.col);
    p_glBindBuffer(0x8892, 0);
    for (int u = s.units - 1; u >= 0; u--) {
        p_glActiveTexture(0x84C0 + u);
        s.tex2d[u] = p_isEnabled(0x0DE1);
        p_glDisable(0x0DE1);
        p_glClientActiveTexture(0x84C0 + u);
        if (u) p_glDisableClientState(0x8078);
    }
    p_glGetIntegerv(0x8069, &s.bound);
    p_glGetTexEnviv(0x2300, 0x2200, &s.env);
    p_glTexEnvi(0x2300, 0x2200, 0x2100);  // MODULATE
    p_shadeModel(0x1D01);                 // SMOOTH
    p_glEnableClientState(0x8074); p_glEnableClientState(0x8076); p_glEnableClientState(0x8078);
}
static void restore() {
    State& s = g_st;
    p_glBindTexture(0x0DE1, (GLuint)s.bound);
    p_glTexEnvi(0x2300, 0x2200, s.env);
    p_shadeModel((GLenum)s.shade);
    for (int u = 0; u < s.units; u++) {
        p_glActiveTexture(0x84C0 + u);
        if (s.tex2d[u]) p_glEnable(0x0DE1); else p_glDisable(0x0DE1);
        p_glClientActiveTexture(0x84C0 + u);
        restore_array(g_tex[u], 0x8078, [](const ArrState& a) { p_glTexCoordPointer(a.size, a.type, a.stride, a.ptr); });
    }
    restore_array(g_vtx, 0x8074, [](const ArrState& a) { p_glVertexPointer(a.size, a.type, a.stride, a.ptr); });
    restore_array(g_col, 0x8076, [](const ArrState& a) { p_glColorPointer(a.size, a.type, a.stride, a.ptr); });
    p_glClientActiveTexture(0x84C0 + g_client_unit);
    p_glBindBuffer(0x8892, g_array_buffer);
    p_glActiveTexture((GLenum)s.active);
    p_glMatrixMode((GLenum)s.matrix);
    p_glViewport(s.view[0], s.view[1], s.view[2], s.view[3]);
    p_glBlendFunc((GLenum)s.src, (GLenum)s.dst);
    p_glColor4f(s.col[0], s.col[1], s.col[2], s.col[3]);
    for (int i = 0; i < 8; i++) if (s.cap[i]) p_glEnable(State::CAPS[i]); else p_glDisable(State::CAPS[i]);
}
}  // namespace ov
