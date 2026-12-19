// pollywox-snapshot - render the native editor offscreen to PNG files (no window, no audio).
//
//   pollywox-snapshot <plugin.so> <ui-dir> <out-prefix> [--program N] [--click X,Y] [--drag X,Y,DX,DY] [--page N]
//
// Writes <out-prefix>-<PAGE>.png for every page (or only --page N). --click and
// --drag are applied in order to the current page before rendering, which
// exercises the same input path as the real editor. Used by `make check-ui`.

#include "mpc_vst2_abi.h"
#include "ui_view.h"

#include <cairo.h>
#include <dlfcn.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

VstIntPtr hostCb(AEffect*, VstInt32 op, VstInt32, VstIntPtr, void*, float)
{
    return op == audioMasterVersion ? 2400 : 0;
}

struct Access : pwx::ParamAccess
{
    AEffect* e = nullptr;
    float get(int i) override { return e->getParameter(e, i); }
    void set(int i, float v) override { e->setParameter(e, i, v); }
    std::string display(int i) override
    {
        char val[80] = {0}, unit[80] = {0};
        e->dispatcher(e, effGetParamDisplay, i, 0, val, 0.0f);
        e->dispatcher(e, effGetParamLabel, i, 0, unit, 0.0f);
        std::string s = val;
        if (unit[0]) { s += " "; s += unit; }
        return s;
    }
};

} // namespace

int main(int argc, char** argv)
{
    if (argc < 4)
    {
        std::fprintf(stderr, "usage: %s <plugin.so> <ui-dir> <out-prefix> [--program N] [--page N] [--click X,Y] [--drag X,Y,DX,DY]\n", argv[0]);
        return 2;
    }
    void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) { std::fprintf(stderr, "snapshot: %s\n", dlerror()); return 1; }
    auto entry = (AEffect * (*)(audioMasterCallback)) dlsym(lib, "VSTPluginMain");
    AEffect* e = entry ? entry(&hostCb) : nullptr;
    if (!e) { std::fprintf(stderr, "snapshot: plugin did not initialise\n"); return 1; }
    e->dispatcher(e, effOpen, 0, 0, nullptr, 0.0f);

    pwx::UiView view;
    std::string err;
    if (!view.load(argv[2], &err)) { std::fprintf(stderr, "snapshot: %s\n", err.c_str()); return 1; }
    Access acc;
    acc.e = e;
    view.setParamAccess(&acc);

    int onlyPage = -1;
    for (int i = 4; i < argc; ++i)
    {
        std::string a = argv[i];
        if (a == "--program" && i + 1 < argc) e->dispatcher(e, effSetProgram, 0, std::atoi(argv[++i]), nullptr, 0.0f);
        else if (a == "--page" && i + 1 < argc) { onlyPage = std::atoi(argv[++i]); view.setPage(onlyPage); }
        else if (a == "--click" && i + 1 < argc)
        {
            double x, y;
            if (std::sscanf(argv[++i], "%lf,%lf", &x, &y) == 2) { view.mouseDown(x, y, 1, false, 0); view.mouseUp(x, y); }
        }
        else if (a == "--drag" && i + 1 < argc)
        {
            double x, y, dx, dy;
            if (std::sscanf(argv[++i], "%lf,%lf,%lf,%lf", &x, &y, &dx, &dy) == 4)
            {
                view.mouseDown(x, y, 1, false, 0);
                for (int k = 1; k <= 10; ++k) view.mouseMove(x + dx * k / 10, y + dy * k / 10, 0);
                if (i + 1 >= argc || std::string(argv[i + 1]) != "--hold") view.mouseUp(x + dx, y + dy);
                else ++i;
            }
        }
    }

    int written = 0;
    const int start = view.page();
    for (int p = 0; p < view.numPages(); ++p)
    {
        if (onlyPage >= 0 && p != onlyPage) continue;
        view.setPage(p);
        cairo_surface_t* s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, view.width(), view.height());
        cairo_t* cr = cairo_create(s);
        view.draw(cr);
        cairo_destroy(cr);
        char name[64];
        std::snprintf(name, sizeof(name), "-%d.png", p);
        std::string out = std::string(argv[3]) + name;
        if (cairo_surface_write_to_png(s, out.c_str()) == CAIRO_STATUS_SUCCESS) { ++written; std::printf("%s\n", out.c_str()); }
        cairo_surface_destroy(s);
    }
    view.setPage(start);
    e->dispatcher(e, effClose, 0, 0, nullptr, 0.0f);
    return written > 0 ? 0 : 1;
}
