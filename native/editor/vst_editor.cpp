// vst_editor.cpp - Linux VST2 entry point that adds the photoreal editor window.
//
// The plugin source (src/Pollywox.cpp) is compiled unchanged, with
// -DVSTPluginMain=PollywoxCoreMain, so its MPC_PLUGIN_ENTRY becomes an
// internal function. This file provides the real VSTPluginMain: it creates
// the effect through PollywoxCoreMain, then wraps the dispatcher to answer
// the editor opcodes (effEditGetRect / Open / Close / Idle) and sets
// effFlagsHasEditor. The MPC builds never see this file.
//
// The editor owns its own X11 connection and event thread, so it does not
// depend on the host calling effEditIdle. UI assets are read at run time from
// the "pollywox-ui" folder next to the .so (or $POLLYWOX_UI_DIR).

#include "mpc_vst2_abi.h"
#include "ui_view.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <cairo-xlib.h>
#include <dlfcn.h>
#include <poll.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>

extern "C" AEffect* PollywoxCoreMain(audioMasterCallback host);

namespace {

struct VstAccess : pwx::ParamAccess
{
    AEffect* e = nullptr;
    AEffectDispatcherProc dispatch = nullptr;
    audioMasterCallback host = nullptr;

    float get(int i) override { return e->getParameter(e, i); }
    void set(int i, float v) override
    {
        e->setParameter(e, i, v);
        if (host) host(e, audioMasterAutomate, i, 0, nullptr, v);
    }
    void beginEdit(int i) override { if (host) host(e, audioMasterBeginEdit, i, 0, nullptr, 0.0f); }
    void endEdit(int i) override { if (host) host(e, audioMasterEndEdit, i, 0, nullptr, 0.0f); }
    std::string display(int i) override
    {
        char val[80] = {0}, unit[80] = {0};
        dispatch(e, effGetParamDisplay, i, 0, val, 0.0f);
        dispatch(e, effGetParamLabel, i, 0, unit, 0.0f);
        std::string s = val;
        if (unit[0]) { s += " "; s += unit; }
        return s;
    }
};

struct Editor
{
    AEffect* effect = nullptr;
    AEffectDispatcherProc original = nullptr;
    audioMasterCallback host = nullptr;
    VstAccess access;
    pwx::UiView view;
    bool loaded = false;
    std::string loadError;
    ERect rect{};

    Display* dpy = nullptr;
    Window win = 0;
    std::thread thread;
    std::atomic<bool> running{false};
    int lastPage = 0;

    void loop();
    bool open(void* parent);
    void close();
};

std::mutex gMutex;
std::map<AEffect*, Editor*> gEditors;

Editor* editorOf(AEffect* e)
{
    std::lock_guard<std::mutex> lock(gMutex);
    auto it = gEditors.find(e);
    return it == gEditors.end() ? nullptr : it->second;
}

std::string uiDir()
{
    if (const char* env = std::getenv("POLLYWOX_UI_DIR")) return env;
    Dl_info info;
    if (dladdr((void*)&editorOf, &info) && info.dli_fname)
    {
        std::string p = info.dli_fname;
        size_t slash = p.rfind('/');
        return (slash == std::string::npos ? std::string(".") : p.substr(0, slash)) + "/pollywox-ui";
    }
    return "pollywox-ui";
}

unsigned modsOf(unsigned state) { return ((state & ShiftMask) ? 1u : 0u) | ((state & ControlMask) ? 2u : 0u); }

bool Editor::open(void* parent)
{
    if (!loaded || win) return false;
    dpy = XOpenDisplay(nullptr);
    if (!dpy) { std::fprintf(stderr, "[pollywox] cannot open X display\n"); return false; }
    const int w = view.width(), h = view.height();
    win = XCreateSimpleWindow(dpy, (Window)(uintptr_t)parent, 0, 0, (unsigned)w, (unsigned)h, 0, 0, 0);
    XSelectInput(dpy, win, ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                           StructureNotifyMask | LeaveWindowMask);
    XSizeHints hints{};
    hints.flags = PMinSize | PMaxSize;
    hints.min_width = hints.max_width = w;
    hints.min_height = hints.max_height = h;
    XSetWMNormalHints(dpy, win, &hints);
    XMapWindow(dpy, win);
    XFlush(dpy);
    running = true;
    thread = std::thread([this] { loop(); });
    return true;
}

void Editor::close()
{
    if (!win) return;
    running = false;
    if (thread.joinable()) thread.join();
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    win = 0;
    dpy = nullptr;
}

void Editor::loop()
{
    const int w = view.width(), h = view.height();
    cairo_surface_t* back = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    cairo_surface_t* front = cairo_xlib_surface_create(dpy, win, DefaultVisual(dpy, DefaultScreen(dpy)), w, h);
    bool dirty = true;
    Time lastClick = 0;
    int lastX = -100, lastY = -100;
    auto lastPoll = std::chrono::steady_clock::now();
    while (running)
    {
        while (XPending(dpy))
        {
            XEvent ev;
            XNextEvent(dpy, &ev);
            switch (ev.type)
            {
                case Expose: dirty = true; break;
                case ButtonPress:
                {
                    const XButtonEvent& b = ev.xbutton;
                    if (b.button == 4 || b.button == 5)
                        dirty |= view.wheel(b.x, b.y, b.button == 4 ? 1 : -1, modsOf(b.state));
                    else
                    {
                        const bool dbl = b.button == 1 && (b.time - lastClick) < 320 &&
                                         std::abs(b.x - lastX) < 5 && std::abs(b.y - lastY) < 5;
                        if (b.button == 1) { lastClick = dbl ? 0 : b.time; lastX = b.x; lastY = b.y; }
                        dirty |= view.mouseDown(b.x, b.y, (int)b.button, dbl, modsOf(b.state));
                    }
                    break;
                }
                case ButtonRelease:
                    if (ev.xbutton.button == 1) dirty |= view.mouseUp(ev.xbutton.x, ev.xbutton.y);
                    break;
                case MotionNotify:
                {
                    // Coalesce motion: only the latest position matters.
                    XEvent next;
                    while (XCheckTypedWindowEvent(dpy, win, MotionNotify, &next)) ev = next;
                    dirty |= view.mouseMove(ev.xmotion.x, ev.xmotion.y, modsOf(ev.xmotion.state));
                    break;
                }
                default: break;
            }
        }
        auto now = std::chrono::steady_clock::now();
        if (now - lastPoll > std::chrono::milliseconds(30))
        {
            lastPoll = now;
            dirty |= view.poll();
        }
        if (dirty)
        {
            cairo_t* cr = cairo_create(back);
            view.draw(cr);
            cairo_destroy(cr);
            cr = cairo_create(front);
            cairo_set_source_surface(cr, back, 0, 0);
            cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
            cairo_paint(cr);
            cairo_destroy(cr);
            cairo_surface_flush(front);
            XFlush(dpy);
            dirty = false;
        }
        pollfd pfd{ConnectionNumber(dpy), POLLIN, 0};
        ::poll(&pfd, 1, 15);
    }
    cairo_surface_destroy(front);
    cairo_surface_destroy(back);
}

VstIntPtr editorDispatcher(AEffect* e, VstInt32 opcode, VstInt32 index, VstIntPtr value, void* ptr, float opt)
{
    Editor* ed = editorOf(e);
    if (!ed) return 0;
    switch (opcode)
    {
        case effEditGetRect:
            if (!ed->loaded || !ptr) return 0;
            *static_cast<ERect**>(ptr) = &ed->rect;
            return 1;
        case effEditOpen:
            return ed->open(ptr) ? 1 : 0;
        case effEditClose:
            ed->close();
            return 1;
        case effEditIdle:
            return 0;
        case effClose:
        {
            ed->close();
            AEffectDispatcherProc orig = ed->original;
            {
                std::lock_guard<std::mutex> lock(gMutex);
                gEditors.erase(e);
            }
            delete ed;
            return orig(e, opcode, index, value, ptr, opt);
        }
        default:
            return ed->original(e, opcode, index, value, ptr, opt);
    }
}

} // namespace

extern "C" __attribute__((visibility("default"))) AEffect* VSTPluginMain(audioMasterCallback host)
{
    AEffect* e = PollywoxCoreMain(host);
    if (!e) return nullptr;
    Editor* ed = new Editor();
    ed->effect = e;
    ed->original = e->dispatcher;
    ed->host = host;
    ed->access.e = e;
    ed->access.dispatch = e->dispatcher;
    ed->access.host = host;
    std::string err;
    const std::string dir = uiDir();
    ed->loaded = ed->view.load(dir, &err);
    if (!ed->loaded)
        std::fprintf(stderr, "[pollywox] editor disabled: %s (UI folder %s)\n", err.c_str(), dir.c_str());
    ed->view.setParamAccess(&ed->access);
    ed->rect.top = 0;
    ed->rect.left = 0;
    ed->rect.bottom = (VstInt16)ed->view.height();
    ed->rect.right = (VstInt16)ed->view.width();
    {
        std::lock_guard<std::mutex> lock(gMutex);
        gEditors[e] = ed;
    }
    e->dispatcher = &editorDispatcher;
    if (ed->loaded) e->flags |= effFlagsHasEditor;
    return e;
}
