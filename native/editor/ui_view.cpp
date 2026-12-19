// ui_view.cpp - see ui_view.h
#include "ui_view.h"
#include "json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace pwx {

namespace {

bool readFile(const std::string& path, std::string& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

Rect rectOf(const Json& a)
{
    Rect r;
    r.x = a[(size_t)0].asNum(); r.y = a[(size_t)1].asNum(); r.w = a[(size_t)2].asNum(); r.h = a[(size_t)3].asNum();
    return r;
}

unsigned parseArgb(const std::string& s, unsigned def)
{
    if (s.size() != 8) return def;
    return (unsigned)std::strtoul(s.c_str(), nullptr, 16);
}

void setArgb(cairo_t* cr, unsigned c, double alphaScale = 1.0)
{
    cairo_set_source_rgba(cr, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0,
                          ((c >> 24) & 255) / 255.0 * alphaScale);
}

void roundedRect(cairo_t* cr, double x, double y, double w, double h, double r)
{
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

std::string upper(std::string s)
{
    for (char& c : s) if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    return s;
}

const unsigned kAccent = 0xffff8a1e;

} // namespace

UiView::~UiView()
{
    for (auto& kv : images_) if (kv.second) cairo_surface_destroy(kv.second);
}

int UiView::paramIndex(const std::string& name) const
{
    for (size_t i = 0; i < params_.size(); ++i) if (params_[i].name == name) return (int)i;
    return -1;
}

cairo_surface_t* UiView::image(const std::string& file)
{
    if (file.empty()) return nullptr;
    auto it = images_.find(file);
    if (it != images_.end()) return it->second;
    cairo_surface_t* s = cairo_image_surface_create_from_png((dir_ + "/" + file).c_str());
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS)
    {
        std::fprintf(stderr, "[pollywox-ui] cannot load %s/%s: %s\n", dir_.c_str(), file.c_str(),
                     cairo_status_to_string(cairo_surface_status(s)));
        cairo_surface_destroy(s);
        s = nullptr;
    }
    images_[file] = s;
    return s;
}

bool UiView::load(const std::string& dir, std::string* err)
{
    dir_ = dir;
    std::string text;
    Json params, ui;
    if (!readFile(dir + "/params.json", text) || !Json::parse(text, params, err))
    {
        if (err && err->empty()) *err = "cannot read " + dir + "/params.json";
        return false;
    }
    for (size_t i = 0; i < params["params"].size(); ++i)
    {
        const Json& p = params["params"][i];
        ParamInfo pi;
        pi.name = p["name"].asStr();
        pi.kind = p["kind"].asStr();
        pi.def = (float)p["default"].asNum();
        if (pi.kind == "choice") pi.steps = (int)p["choices"].size();
        else if (pi.kind == "bool") pi.steps = 2;
        params_.push_back(pi);
    }
    text.clear();
    if (!readFile(dir + "/ui.json", text) || !Json::parse(text, ui, err))
    {
        if (err && err->empty()) *err = "cannot read " + dir + "/ui.json";
        return false;
    }
    canvasW_ = ui["canvas"]["width"].asInt(1280);
    canvasH_ = ui["canvas"]["height"].asInt(628);
    textScale_ = ui["textScale"].asNum(1.0);
    if (const char* e = std::getenv("POLLYWOX_TEXT_SCALE")) { double v = std::atof(e); if (v > 0) textScale_ = v; }
    textScale_ = std::fmax(0.5, std::fmin(textScale_, 4.0));
    for (size_t pi = 0; pi < ui["pages"].size(); ++pi)
    {
        const Json& jp = ui["pages"][pi];
        Page page;
        page.name = jp["name"].asStr();
        page.background = jp["background"].asStr();
        for (size_t wi = 0; wi < jp["widgets"].size(); ++wi)
        {
            const Json& jw = jp["widgets"][wi];
            const std::string type = jw["type"].asStr();
            Widget w;
            w.param = paramIndex(jw["param"].asStr());
            if (type == "knob" || type == "fader")
            {
                w.kind = type == "knob" ? Widget::Knob : Widget::Fader;
                w.image = jw["image"].asStr();
                w.frames = jw["frames"].asInt(1);
                w.img = rectOf(jw["img"]);
                w.hit = rectOf(jw["hit"]);
                w.vertical = jw["drag"].asStr("vertical") == "vertical";
                w.travel = jw["travel"].asNum(0);
                w.cap = jw["cap"].asStr();
                w.cx = jw["center"][(size_t)0].asNum();
                w.cy = jw["center"][(size_t)1].asNum();
                w.capAx = jw["capAnchor"][(size_t)0].asNum();
                w.capAy = jw["capAnchor"][(size_t)1].asNum();
            }
            else if (type == "button")
            {
                w.kind = Widget::Button;
                w.on = jw["on"].asStr();
                w.off = jw["off"].asStr();
                w.img = rectOf(jw["img"]);
                w.hit = rectOf(jw["hit"]);
                w.buttonId = jw["buttonId"].asInt(1);
                w.numButtons = jw["numButtons"].asInt(1);
                w.caption = jw["caption"].asStr();
            }
            else if (type == "display")
            {
                w.kind = Widget::Display;
                w.rect = rectOf(jw["rect"]);
                w.glass = jw["glass"].asStr();
                const Json& t = jw["text"];
                w.textColour = parseArgb(t["color"].asStr(), 0xffffffff);
                w.dimColour = parseArgb(t["dim"].asStr(), 0x80ffffff);
                w.font = t["nativeFont"].asStr("Lato");
                for (size_t ri = 0; ri < jw["rows"].size(); ++ri)
                {
                    const Json& jr = jw["rows"][ri];
                    DisplayRow r;
                    r.param = paramIndex(jr["param"].asStr());
                    r.showName = jr["show"].asStr() == "name";
                    r.follow = jr["follow"].asBool();
                    r.dim = jr["dim"].asBool();
                    r.upper = jr["case"].asStr() == "upper";
                    r.rect = rectOf(jr["rect"]);
                    r.size = jr["size"].asNum(20);
                    r.align = jr["align"].asStr("left");
                    w.rows.push_back(r);
                }
            }
            else continue;
            page.widgets.push_back(w);
        }
        pages_.push_back(std::move(page));
    }
    if (pages_.empty())
    {
        if (err) *err = "ui.json has no pages";
        return false;
    }
    // Preload this page's images so the first frame is complete.
    image(pages_[0].background);
    seen_.assign(params_.size(), -1.0f);
    return true;
}

void UiView::setPage(int p)
{
    if (p >= 0 && p < (int)pages_.size()) page_ = p;
}

float UiView::value(int p) const
{
    if (p < 0) return 0.0f;
    if (access_) return access_->get(p);
    return p < (int)params_.size() ? params_[(size_t)p].def : 0.0f;
}

void UiView::setValue(int p, float v)
{
    if (p < 0) return;
    v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    if (access_) access_->set(p, v);
    lastTouched_ = p;
}

// ---------------------------------------------------------------------------
// drawing
// ---------------------------------------------------------------------------

void UiView::draw(cairo_t* cr)
{
    cairo_save(cr);
    cairo_set_source_rgb(cr, 0.06, 0.06, 0.07);
    cairo_paint(cr);
    const Page& pg = pages_[(size_t)page_];
    if (cairo_surface_t* bg = image(pg.background))
    {
        cairo_set_source_surface(cr, bg, 0, 0);
        cairo_paint(cr);
    }
    for (const Widget& w : pg.widgets) drawWidget(cr, w);
    drawBubble(cr);
    drawTabs(cr);
    cairo_restore(cr);
}

void UiView::drawWidget(cairo_t* cr, const Widget& w)
{
    const float v = value(w.param);
    switch (w.kind)
    {
        case Widget::Knob:
        case Widget::Fader:
        {
            if (w.kind == Widget::Fader && !w.cap.empty())
            {
                // Draw the cap at its exact position (smoother than the MPC's film strip).
                if (cairo_surface_t* cap = image(w.cap))
                {
                    double px = w.cx, py = w.cy;
                    if (w.vertical) py += w.travel * (0.5 - v);
                    else px += w.travel * (v - 0.5);
                    cairo_set_source_surface(cr, cap, std::round(px - w.capAx), std::round(py - w.capAy));
                    cairo_paint(cr);
                    break;
                }
            }
            cairo_surface_t* s = image(w.image);
            if (!s) break;
            int frame = (int)std::lround(v * (w.frames - 1));
            cairo_save(cr);
            cairo_rectangle(cr, w.img.x, w.img.y, w.img.w, w.img.h);
            cairo_clip(cr);
            cairo_set_source_surface(cr, s, w.img.x, w.img.y - frame * w.img.h);
            cairo_paint(cr);
            cairo_restore(cr);
            break;
        }
        case Widget::Button:
        {
            const int n = w.numButtons < 2 ? 2 : w.numButtons;
            const int step = (int)std::lround(v * (n - 1));
            cairo_surface_t* s = image(step == w.buttonId ? w.on : w.off);
            if (!s) break;
            cairo_set_source_surface(cr, s, w.img.x, w.img.y);
            cairo_paint(cr);
            break;
        }
        case Widget::Display:
            drawDisplay(cr, w);
            break;
    }
}

void UiView::drawDisplay(cairo_t* cr, const Widget& w)
{
    for (const DisplayRow& r : w.rows)
    {
        int p = (r.follow && lastTouched_ >= 0) ? lastTouched_ : r.param;
        if (p < 0) continue;
        std::string text = r.showName ? params_[(size_t)p].name
                                      : (access_ ? access_->display(p) : std::string("--"));
        if (r.upper) text = upper(text);
        cairo_select_font_face(cr, w.font.c_str(), CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        double size = r.size;
        cairo_set_font_size(cr, size);
        cairo_text_extents_t te;
        cairo_text_extents(cr, text.c_str(), &te);
        while (te.x_advance > r.rect.w && size > 8)   // shrink long values to fit
        {
            size *= 0.92;
            cairo_set_font_size(cr, size);
            cairo_text_extents(cr, text.c_str(), &te);
        }
        cairo_font_extents_t fe;
        cairo_font_extents(cr, &fe);
        double x = r.rect.x;
        if (r.align == "right") x = r.rect.x + r.rect.w - te.x_advance;
        else if (r.align == "center") x = r.rect.x + (r.rect.w - te.x_advance) / 2;
        const double y = r.rect.y + r.rect.h / 2 + (fe.ascent - fe.descent) / 2;
        const unsigned c = r.dim ? w.dimColour : w.textColour;
        // a soft backlight bloom, then the text itself
        for (int k = 0; k < 8; ++k)
        {
            const double a = k * M_PI / 4;
            setArgb(cr, c, 0.07);
            cairo_move_to(cr, x + 1.6 * std::cos(a), y + 1.6 * std::sin(a));
            cairo_show_text(cr, text.c_str());
        }
        setArgb(cr, c);
        cairo_move_to(cr, x, y);
        cairo_show_text(cr, text.c_str());
    }
    if (cairo_surface_t* g = image(w.glass))
    {
        cairo_set_source_surface(cr, g, w.rect.x, w.rect.y);
        cairo_paint(cr);
    }
}

void UiView::drawBubble(cairo_t* cr)
{
    if (!drag_ || drag_->param < 0 || drag_->kind == Widget::Button) return;
    const std::string text = params_[(size_t)drag_->param].name + "  " + (access_ ? access_->display(drag_->param) : "");
    cairo_select_font_face(cr, "Lato", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    const double s = textScale_;
    cairo_set_font_size(cr, 20 * s);
    cairo_text_extents_t te;
    cairo_text_extents(cr, text.c_str(), &te);
    const double bw = te.x_advance + 26 * s, bh = 36 * s;
    double bx = drag_->hit.x + drag_->hit.w / 2 - bw / 2;
    double by = drag_->hit.y - bh - 8;
    if (by < 4) by = drag_->hit.y + drag_->hit.h + 8;
    bx = std::fmax(4, std::fmin(bx, canvasW_ - bw - 4));
    roundedRect(cr, bx, by, bw, bh, 6);
    cairo_set_source_rgba(cr, 0.05, 0.05, 0.06, 0.88);
    cairo_fill_preserve(cr);
    setArgb(cr, kAccent, 0.9);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    cairo_set_source_rgb(cr, 0.95, 0.93, 0.88);
    cairo_move_to(cr, bx + 13 * s, by + bh / 2 + 7 * s);
    cairo_show_text(cr, text.c_str());
}

void UiView::drawTabs(cairo_t* cr)
{
    const double y0 = canvasH_;
    const double s = textScale_, tbh = tabBarHeight();
    cairo_pattern_t* g = cairo_pattern_create_linear(0, y0, 0, y0 + tbh);
    cairo_pattern_add_color_stop_rgb(g, 0, 0.09, 0.09, 0.10);
    cairo_pattern_add_color_stop_rgb(g, 1, 0.05, 0.05, 0.055);
    cairo_rectangle(cr, 0, y0, canvasW_, tbh);
    cairo_set_source(cr, g);
    cairo_fill(cr);
    cairo_pattern_destroy(g);
    const int n = (int)pages_.size();
    const double tw = tabW();
    cairo_select_font_face(cr, "Lato", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 20 * s);
    for (int i = 0; i < n; ++i)
    {
        const double x = 12 + i * tabStride(), y = y0 + 8 * s, h = tbh - 16 * s;
        roundedRect(cr, x, y, tw, h, 5);
        if (i == page_) setArgb(cr, kAccent, 0.95);
        else if (i == hoverTab_) cairo_set_source_rgb(cr, 0.22, 0.22, 0.24);
        else cairo_set_source_rgb(cr, 0.15, 0.15, 0.165);
        cairo_fill(cr);
        cairo_text_extents_t te;
        cairo_text_extents(cr, pages_[(size_t)i].name.c_str(), &te);
        if (i == page_) cairo_set_source_rgb(cr, 0.08, 0.06, 0.04);
        else cairo_set_source_rgb(cr, 0.78, 0.77, 0.74);
        cairo_move_to(cr, x + (tw - te.x_advance) / 2, y + h / 2 + 7 * s);
        cairo_show_text(cr, pages_[(size_t)i].name.c_str());
    }
}

// ---------------------------------------------------------------------------
// input
// ---------------------------------------------------------------------------

int UiView::tabAt(double x) const
{
    if (x < 12) return -1;
    const int i = (int)((x - 12) / tabStride());
    if (i < 0 || i >= (int)pages_.size() || (x - 12 - i * tabStride()) > tabW()) return -1;
    return i;
}

const Widget* UiView::hitTest(double x, double y) const
{
    const Page& pg = pages_[(size_t)page_];
    for (auto it = pg.widgets.rbegin(); it != pg.widgets.rend(); ++it)
        if (it->kind != Widget::Display && it->param >= 0 && it->hit.contains(x, y)) return &*it;
    return nullptr;
}

bool UiView::mouseDown(double x, double y, int button, bool doubleClick, unsigned mods)
{
    if (y >= canvasH_)
    {
        const int i = tabAt(x);
        if (i >= 0) { page_ = i; drag_ = nullptr; return true; }
        return false;
    }
    if (button != 1) return false;
    const Widget* w = hitTest(x, y);
    if (!w) return false;
    lastTouched_ = w->param;
    if (w->kind == Widget::Button)
    {
        if (access_) access_->beginEdit(w->param);
        if (w->numButtons <= 1) setValue(w->param, value(w->param) >= 0.5f ? 0.0f : 1.0f);
        else setValue(w->param, (float)w->buttonId / (float)(w->numButtons - 1));
        if (access_) access_->endEdit(w->param);
        return true;
    }
    if (doubleClick || (mods & 2))
    {
        if (access_) access_->beginEdit(w->param);
        setValue(w->param, params_[(size_t)w->param].def);
        if (access_) access_->endEdit(w->param);
        return true;
    }
    drag_ = w;
    dragX_ = x; dragY_ = y;
    dragStart_ = value(w->param);
    if (access_) access_->beginEdit(w->param);
    // Clicking a fader track (not the cap) jumps the cap there.
    if (w->kind == Widget::Fader && w->travel > 0)
    {
        const double capPos = w->vertical ? w->cy + w->travel * (0.5 - dragStart_) : w->cx + w->travel * (dragStart_ - 0.5);
        const double pos = w->vertical ? y : x;
        if (std::fabs(pos - capPos) > 22)
        {
            float v = w->vertical ? (float)(0.5 - (y - w->cy) / w->travel) : (float)(0.5 + (x - w->cx) / w->travel);
            setValue(w->param, v);
            dragStart_ = value(w->param);
        }
    }
    return true;
}

bool UiView::mouseMove(double x, double y, unsigned mods)
{
    if (!drag_)
    {
        int h = -1;
        if (y >= canvasH_) h = tabAt(x);
        if (h != hoverTab_) { hoverTab_ = h; return true; }
        return false;
    }
    const double fine = (mods & 1) ? 0.2 : 1.0;
    float v;
    if (drag_->kind == Widget::Fader && drag_->travel > 0)
    {
        const double d = drag_->vertical ? (dragY_ - y) : (x - dragX_);
        v = dragStart_ + (float)(d * fine / drag_->travel);
    }
    else
    {
        const double d = (dragY_ - y) + 0.35 * (x - dragX_);
        v = dragStart_ + (float)(d * fine / 220.0);
    }
    if (mods & 1) { dragStart_ = v; dragX_ = x; dragY_ = y; }   // re-anchor so fine mode does not jump
    setValue(drag_->param, v);
    return true;
}

bool UiView::mouseUp(double, double)
{
    if (!drag_) return false;
    if (access_) access_->endEdit(drag_->param);
    drag_ = nullptr;
    return true;
}

bool UiView::wheel(double x, double y, int direction, unsigned mods)
{
    const Widget* w = hitTest(x, y);
    if (!w || w->kind == Widget::Button) return false;
    const ParamInfo& pi = params_[(size_t)w->param];
    float step = pi.steps > 1 ? 1.0f / (float)(pi.steps - 1) : ((mods & 1) ? 0.002f : 0.01f);
    if (access_) access_->beginEdit(w->param);
    setValue(w->param, value(w->param) + step * (float)direction);
    if (access_) access_->endEdit(w->param);
    return true;
}

bool UiView::poll()
{
    if (!access_) return false;
    bool changed = false;
    for (size_t i = 0; i < seen_.size(); ++i)
    {
        float v = access_->get((int)i);
        if (v != seen_[i]) { seen_[i] = v; changed = true; }
    }
    return changed;
}

} // namespace pwx
