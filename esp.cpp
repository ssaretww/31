#include <jni.h>
#include <android/log.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <unistd.h>
#include <cmath>
#include <vector>
#include <mutex>
#include <string>
#include <cstring>
#include <cstdint>
#include <utility>

#define LOG_TAG "ESP"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

typedef void* (*il2cpp_domain_get_t)();
typedef void** (*il2cpp_domain_get_assemblies_t)(void*, size_t*);
typedef void* (*il2cpp_assembly_get_image_t)(void*);
typedef const char* (*il2cpp_image_get_name_t)(void*);
typedef size_t (*il2cpp_image_get_class_count_t)(void*);
typedef void* (*il2cpp_image_get_class_t)(void*, size_t);
typedef const char* (*il2cpp_class_get_name_t)(void*);
typedef void* (*il2cpp_class_get_fields_t)(void*, void**);
typedef const char* (*il2cpp_field_get_name_t)(void*);
typedef void* (*il2cpp_field_get_type_t)(void*);
typedef uint32_t (*il2cpp_field_get_offset_t)(void*);
typedef char* (*il2cpp_type_get_name_t)(void*);
typedef void (*il2cpp_free_t)(void*);
typedef void* (*il2cpp_class_get_method_from_name_t)(void*, const char*, int);
typedef void* (*il2cpp_runtime_invoke_t)(void*, void*, void**, void**);
typedef void* (*il2cpp_class_get_type_t)(void*);
typedef void* (*il2cpp_type_get_object_t)(void*);
typedef void* (*il2cpp_thread_attach_t)(void*);

static il2cpp_domain_get_t f_domain_get;
static il2cpp_domain_get_assemblies_t f_domain_asms;
static il2cpp_assembly_get_image_t f_asm_img;
static il2cpp_image_get_name_t f_img_name;
static il2cpp_image_get_class_count_t f_img_cc;
static il2cpp_image_get_class_t f_img_c;
static il2cpp_class_get_name_t f_cls_name;
static il2cpp_class_get_fields_t f_cls_fields;
static il2cpp_field_get_name_t f_f_name;
static il2cpp_field_get_type_t f_f_type;
static il2cpp_field_get_offset_t f_f_off;
static il2cpp_type_get_name_t f_t_name;
static il2cpp_free_t f_free;
static il2cpp_class_get_method_from_name_t f_cls_method;
static il2cpp_runtime_invoke_t f_invoke;
static il2cpp_class_get_type_t f_cls_type;
static il2cpp_type_get_object_t f_type_obj;
static il2cpp_thread_attach_t f_thread_attach;

struct Box { float x, y, w, h; float r, g, b; };
static std::vector<Box> g_boxes;
static std::mutex g_mtx;
static int g_w = 0, g_h = 0;

static GLuint g_prog = 0, g_vbo = 0;
static GLint g_aPos = -1, g_uColor = -1;

static const char* VS = "attribute vec2 pos; void main(){ gl_Position = vec4(pos,0.0,1.0); }";
static const char* FS = "precision mediump float; uniform vec4 color; void main(){ gl_FragColor = color; }";

static GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    return s;
}

static void initGL() {
    if (g_prog) return;
    GLuint vs = compile(GL_VERTEX_SHADER, VS);
    GLuint fs = compile(GL_FRAGMENT_SHADER, FS);
    g_prog = glCreateProgram();
    glAttachShader(g_prog, vs);
    glAttachShader(g_prog, fs);
    glLinkProgram(g_prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    g_aPos = glGetAttribLocation(g_prog, "pos");
    g_uColor = glGetUniformLocation(g_prog, "color");
    glGenBuffers(1, &g_vbo);
}

static void drawBox(const Box& b) {
    auto ndc = [](float px, float py, float w, float h) {
        return std::pair<float,float>{(px / w) * 2.0f - 1.0f, 1.0f - (py / h) * 2.0f};
    };
    auto p1 = ndc(b.x, b.y, g_w, g_h);
    auto p2 = ndc(b.x + b.w, b.y, g_w, g_h);
    auto p3 = ndc(b.x + b.w, b.y + b.h, g_w, g_h);
    auto p4 = ndc(b.x, b.y + b.h, g_w, g_h);
    float v[] = {
        p1.first,p1.second, p2.first,p2.second,
        p2.first,p2.second, p3.first,p3.second,
        p3.first,p3.second, p4.first,p4.second,
        p4.first,p4.second, p1.first,p1.second
    };
    glUseProgram(g_prog);
    glUniform4f(g_uColor, b.r, b.g, b.b, 1.0f);
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(g_aPos);
    glVertexAttribPointer(g_aPos, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glDrawArrays(GL_LINES, 0, 8);
}

typedef EGLBoolean (*eglSwapBuffers_t)(EGLDisplay, EGLSurface);
static eglSwapBuffers_t orig_eglSwapBuffers = nullptr;

extern "C" EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
    if (!orig_eglSwapBuffers) {
        void* h = dlopen("libEGL.so", RTLD_NOW);
        orig_eglSwapBuffers = (eglSwapBuffers_t)dlsym(h ? h : RTLD_NEXT, "eglSwapBuffers");
    }
    EGLint w = 0, h = 0;
    eglQuerySurface(dpy, surface, EGL_WIDTH, &w);
    eglQuerySurface(dpy, surface, EGL_HEIGHT, &h);
    if (w > 0 && h > 0) {
        g_w = w; g_h = h;
        initGL();
        std::lock_guard<std::mutex> lk(g_mtx);
        if (!g_boxes.empty()) {
            glViewport(0, 0, w, h);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_CULL_FACE);
            glLineWidth(3.0f);
            for (const auto& b : g_boxes) drawBox(b);
        }
    }
    return orig_eglSwapBuffers(dpy, surface);
}

static std::string cstr(const char* p) { return p ? std::string(p) : ""; }

struct LibFindCtx {
    const char* needle;
    void* handle;
};

static int libFindCallback(struct dl_phdr_info* info, size_t, void* data) {
    auto* c = (LibFindCtx*)data;
    if (info->dlpi_name && strstr(info->dlpi_name, c->needle)) {
        void* h = dlopen(info->dlpi_name, RTLD_NOW | RTLD_NOLOAD);
        if (!h) h = dlopen(info->dlpi_name, RTLD_NOW);
        if (h) {
            c->handle = h;
            return 1;
        }
    }
    return 0;
}

static void* findLoadedLib(const char* needle) {
    LibFindCtx ctx{needle, nullptr};
    dl_iterate_phdr(libFindCallback, &ctx);
    return ctx.handle;
}

static void loadIl2cpp() {
    void* h = dlopen("libil2cpp.so", RTLD_NOW);
    if (!h) h = findLoadedLib("libil2cpp.so");
    if (!h) h = findLoadedLib("il2cpp");
    if (!h) return;

    f_domain_get = (il2cpp_domain_get_t)dlsym(h, "il2cpp_domain_get");
    f_domain_asms = (il2cpp_domain_get_assemblies_t)dlsym(h, "il2cpp_domain_get_assemblies");
    f_asm_img = (il2cpp_assembly_get_image_t)dlsym(h, "il2cpp_assembly_get_image");
    f_img_name = (il2cpp_image_get_name_t)dlsym(h, "il2cpp_image_get_name");
    f_img_cc = (il2cpp_image_get_class_count_t)dlsym(h, "il2cpp_image_get_class_count");
    f_img_c = (il2cpp_image_get_class_t)dlsym(h, "il2cpp_image_get_class");
    f_cls_name = (il2cpp_class_get_name_t)dlsym(h, "il2cpp_class_get_name");
    f_cls_fields = (il2cpp_class_get_fields_t)dlsym(h, "il2cpp_class_get_fields");
    f_f_name = (il2cpp_field_get_name_t)dlsym(h, "il2cpp_field_get_name");
    f_f_type = (il2cpp_field_get_type_t)dlsym(h, "il2cpp_field_get_type");
    f_f_off = (il2cpp_field_get_offset_t)dlsym(h, "il2cpp_field_get_offset");
    f_t_name = (il2cpp_type_get_name_t)dlsym(h, "il2cpp_type_get_name");
    f_free = (il2cpp_free_t)dlsym(h, "il2cpp_free");
    f_cls_method = (il2cpp_class_get_method_from_name_t)dlsym(h, "il2cpp_class_get_method_from_name");
    f_invoke = (il2cpp_runtime_invoke_t)dlsym(h, "il2cpp_runtime_invoke");
    f_cls_type = (il2cpp_class_get_type_t)dlsym(h, "il2cpp_class_get_type");
    f_type_obj = (il2cpp_type_get_object_t)dlsym(h, "il2cpp_type_get_object");
    f_thread_attach = (il2cpp_thread_attach_t)dlsym(h, "il2cpp_thread_attach");
}

static void* findImage(void* dom, const char* name) {
    if (!dom || !f_domain_asms) return nullptr;
    size_t cnt = 0;
    void** asms = f_domain_asms(dom, &cnt);
    if (!asms) return nullptr;
    for (size_t i = 0; i < cnt; i++) {
        void* img = f_asm_img(asms[i]);
        if (img && cstr(f_img_name(img)) == name) return img;
    }
    return nullptr;
}

static std::string typeName(void* field) {
    void* t = f_f_type(field);
    if (!t) return "";
    char* s = f_t_name(t);
    std::string out = cstr(s);
    if (s && f_free) f_free(s);
    return out;
}

static void* g_camCls = nullptr, *g_objCls = nullptr, *g_playerCls = nullptr;
static void* g_getMain = nullptr, *g_getV = nullptr, *g_getP = nullptr, *g_findObjs = nullptr;
static int g_posOff = -1, g_teamOff = -1, g_teamSize = 0;
static bool g_found = false;

static void scanClasses(void* dom) {
    void* img = findImage(dom, "Assembly-CSharp");
    if (!img) return;
    size_t cc = f_img_cc(img);
    std::vector<void*> cands;
    for (size_t i = 0; i < cc; i++) {
        void* c = f_img_c(img, i);
        if (!c) continue;
        std::string n = cstr(f_cls_name(c));
        if (n == "Camera") g_camCls = c;
        if (n == "Object" && !g_objCls) g_objCls = c;
        if (n.find("Player") != std::string::npos || n.find("Entity") != std::string::npos ||
            n.find("Avatar") != std::string::npos || n.find("Character") != std::string::npos) {
            cands.push_back(c);
        }
    }
    for (void* c : cands) {
        int posOff = -1, teamOff = -1, teamSz = 0;
        void* it = nullptr;
        void* f = f_cls_fields(c, &it);
        while (f) {
            std::string fn = cstr(f_f_name(f));
            std::string ft = typeName(f);
            uint32_t off = f_f_off(f);
            if (ft == "UnityEngine.Vector3" &&
                (fn.find("pos") != std::string::npos || fn.find("position") != std::string::npos))
                posOff = (int)off;
            if ((fn.find("team") != std::string::npos || fn.find("ally") != std::string::npos ||
                 fn.find("side") != std::string::npos) &&
                (ft == "System.Boolean" || ft == "System.Byte" || ft == "System.Int32")) {
                teamOff = (int)off;
                teamSz = (ft == "System.Int32") ? 4 : 1;
            }
            f = f_cls_fields(c, &it);
        }
        if (posOff >= 0) {
            g_playerCls = c; g_posOff = posOff; g_teamOff = teamOff; g_teamSize = teamSz;
            LOGI("Player=%s pos=0x%x team=0x%x", cstr(f_cls_name(c)).c_str(), posOff, teamOff);
            break;
        }
    }
    if (g_camCls) {
        g_getMain = f_cls_method(g_camCls, "get_main", 0);
        g_getV = f_cls_method(g_camCls, "get_worldToCameraMatrix", 0);
        g_getP = f_cls_method(g_camCls, "get_projectionMatrix", 0);
    }
    if (g_objCls && g_playerCls) g_findObjs = f_cls_method(g_objCls, "FindObjectsOfType", 1);
    g_found = (g_getMain && g_getV && g_getP && g_findObjs && g_playerCls && g_posOff >= 0);
    LOGI("Ready=%d", g_found ? 1 : 0);
}

static void readMat(void* obj, void* method, float out[16]) {
    void* exc = nullptr;
    void* ret = f_invoke(method, obj, nullptr, &exc);
    if (!ret) return;
    float* p = (float*)((char*)ret + 0x10);
    for (int i = 0; i < 16; i++) out[i] = p[i];
}

static void* worker(void*) {
    while (!f_domain_get) { loadIl2cpp(); usleep(200000); }
    void* dom = nullptr;
    while (!(dom = f_domain_get())) usleep(200000);
    if (f_thread_attach) f_thread_attach(dom);
    while (true) {
        if (!g_found) { scanClasses(dom); usleep(500000); continue; }
        void* exc = nullptr;
        void* cam = f_invoke(g_getMain, nullptr, nullptr, &exc);
        if (!cam) { usleep(100000); continue; }
        float V[16], P[16], M[16];
        readMat(cam, g_getV, V);
        readMat(cam, g_getP, P);
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++) {
                float s = 0;
                for (int k = 0; k < 4; k++) s += P[i + k * 4] * V[k + j * 4];
                M[i + j * 4] = s;
            }
        void* typeObj = f_type_obj(f_cls_type(g_playerCls));
        void* params[1] = { typeObj };
        exc = nullptr;
        void* arr = f_invoke(g_findObjs, nullptr, params, &exc);
        std::vector<Box> nb;
        if (arr && g_w > 0 && g_h > 0) {
            int len = *(int*)((char*)arr + 0x18);
            void** data = (void**)((char*)arr + 0x20);
            for (int i = 0; i < len && i < 64; i++) {
                void* pl = data[i];
                if (!pl) continue;
                char* base = (char*)pl;
                float x = *(float*)(base + g_posOff);
                float y = *(float*)(base + g_posOff + 4);
                float z = *(float*)(base + g_posOff + 8);
                auto proj = [&](float wx, float wy, float wz, float& ox, float& oy) -> bool {
                    float cx = M[0]*wx + M[4]*wy + M[8]*wz + M[12];
                    float cy = M[1]*wx + M[5]*wy + M[9]*wz + M[13];
                    float cw = M[3]*wx + M[7]*wy + M[11]*wz + M[15];
                    if (cw < 0.01f) return false;
                    ox = (cx / cw * 0.5f + 0.5f) * g_w;
                    oy = (1.0f - (cy / cw * 0.5f + 0.5f)) * g_h;
                    return true;
                };
                float fx, fy, hx, hy;
                if (!proj(x, y, z, fx, fy)) continue;
                if (!proj(x, y + 1.8f, z, hx, hy)) continue;
                float h = fabsf(fy - hy);
                if (h < 2 || h > g_h) continue;
                float w = h * 0.5f;
                bool ally = false;
                if (g_teamOff >= 0) {
                    ally = (g_teamSize == 1) ? (*(uint8_t*)(base + g_teamOff) != 0)
                                             : (*(int32_t*)(base + g_teamOff) != 0);
                }
                Box b;
                b.x = fx - w / 2.0f; b.y = hy; b.w = w; b.h = h;
                b.r = ally ? 0.0f : 1.0f;
                b.g = ally ? 1.0f : 0.0f;
                b.b = 0.0f;
                nb.push_back(b);
            }
        }
        { std::lock_guard<std::mutex> lk(g_mtx); g_boxes.swap(nb); }
        usleep(33000);
    }
    return nullptr;
}

__attribute__((constructor))
static void onLoad() {
    pthread_t th;
    pthread_create(&th, nullptr, worker, nullptr);
}

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* reserved) {
    return JNI_VERSION_1_6;
}
