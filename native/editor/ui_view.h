// ui_view.h - the Pollywox editor, independent of any window system.
//
// Loads the resolved layout (ui.json written by tools/render_art.py), the
// parameter list (params.json from the SDK build) and the rendered PNGs, draws
// a page with cairo and turns mouse input into parameter changes. The X11
// editor window, the offscreen snapshot tool and (later) other front ends all
// drive this one class, so the native UI behaves the same everywhere.
#pragma once

#include <cairo.h>

#include <map>
#include <string>
#include <vector>

namespace pwx {

// How the view reads and writes plugin parameters (normalised 0..1).
struct ParamAccess
{
    virtual ~ParamAccess() = default;
    virtual float get(int index) = 0;
    virtual void set(int index, float value) = 0;          // also tells the host (automation)
    virtual void beginEdit(int index) { (void)index; }
    virtual void endEdit(int index) { (void)index; }
    virtual std::string display(int index) = 0;            // value text incl. unit, e.g. "2200 Hz"
};

struct Rect
{
    double x = 0, y = 0, w = 0, h = 0;
    bool contains(double px, double py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

struct ParamInfo
{
    std::string name;
    std::string kind;        // float, int, bool, choice
    float def = 0.0f;        // normalised default
    int steps = 0;           // number of discrete values (choices / bool), 0 = continuous
};

struct DisplayRow
{
    int param = -1;
    bool showName = false;
    bool follow = false;
    bool dim = false;
    bool upper = false;
    Rect rect;
    double size = 20;
    std::string align = "left";
};

struct Widget
{
    enum Kind { Knob, Fader, Button, Display } kind = Knob;
    int param = -1;
    std::string image, on, off, cap, glass;
    int frames = 1;
    Rect img, hit;
    bool vertical = true;
    double travel = 0;
    double cx = 0, cy = 0, capAx = 0, capAy = 0;
    int buttonId = 1, numButtons = 1;
    std::string caption;
    // display
    Rect rect;
    std::vector<DisplayRow> rows;
    unsigned textColour = 0xffffffff, dimColour = 0x80ffffff;
    std::string font = "Lato";
};

struct Page
{
    std::string name;
    std::string background;
    std::vector<Widget> widgets;
};

class UiView
{
public:
    UiView() = default;
    ~UiView();
    UiView(const UiView&) = delete;
    UiView& operator=(const UiView&) = delete;

    // dir holds ui.json, params.json and the PNGs. Returns false and sets err on failure.
    bool load(const std::string& dir, std::string* err);

    int width() const { return canvasW_; }
    int height() const { return canvasH_ + tabBarHeight(); }
    int numPages() const { return (int)pages_.size(); }
    int page() const { return page_; }
    void setPage(int p);
    const std::vector<ParamInfo>& params() const { return params_; }
    int paramIndex(const std::string& name) const;

    void setParamAccess(ParamAccess* p) { access_ = p; }
    void draw(cairo_t* cr);

    // Input, in view pixels. mods: bit 0 shift, bit 1 ctrl. Returns true if a redraw is needed.
    bool mouseDown(double x, double y, int button, bool doubleClick, unsigned mods);
    bool mouseMove(double x, double y, unsigned mods);
    bool mouseUp(double x, double y);
    bool wheel(double x, double y, int direction, unsigned mods);

    // True if any parameter changed since the last call (host automation, presets).
    bool poll();

    // Text scale from ui.json ("textScale"), overridable with $POLLYWOX_TEXT_SCALE.
    double textScale() const { return textScale_; }
    int tabBarHeight() const { return (int)(56 * textScale_ + 0.5); }

private:
    cairo_surface_t* image(const std::string& file);
    void drawWidget(cairo_t* cr, const Widget& w);
    void drawDisplay(cairo_t* cr, const Widget& w);
    void drawTabs(cairo_t* cr);
    void drawBubble(cairo_t* cr);
    const Widget* hitTest(double x, double y) const;
    float value(int p) const;
    void setValue(int p, float v);

    std::string dir_;
    int canvasW_ = 1280, canvasH_ = 628;
    double textScale_ = 1.0;
    double tabW() const { return 170 * textScale_; }
    double tabStride() const { return tabW() + 10; }
    int tabAt(double x) const;
    std::vector<Page> pages_;
    std::vector<ParamInfo> params_;
    std::map<std::string, cairo_surface_t*> images_;
    ParamAccess* access_ = nullptr;
    int page_ = 0;

    // interaction state
    const Widget* drag_ = nullptr;
    double dragX_ = 0, dragY_ = 0;
    float dragStart_ = 0;
    int lastTouched_ = -1;
    std::vector<float> seen_;
    int hoverTab_ = -1;
};

} // namespace pwx
