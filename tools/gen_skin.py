#!/usr/bin/env python3
"""Generate the MPC / Force skin (TUI.json, Q-Links.json + images) for Pollywox.

    python3 tools/gen_skin.py [--ui build/art/ui.json] [--params build/params.json] [--out skins]

Input is the resolved layout written by tools/render_art.py and the parameter
list the SDK build dumps (build/params.json). Output goes to skins/, which the
SDK's build.py copies verbatim into "Plugin Skins/".

Mapping of our widgets onto the MPC scripted UI (docs/ui-reference.md in the SDK):
  page background  -> Image, first child of the tab, 0 0 1280 628
  knob, fader      -> custom component: Focus + Knob FilmStrip (vertical or
                      horizontal drag); touch banks the Q-Links, double tap /
                      Enter opens the knob (or menu) overlay
  button, radio    -> custom component: Focus + Button (on/off images,
                      buttonId / numButtonsInGroup for radio groups)
  display          -> Label widgets (Name / Value of a parameter) over the
                      LCD in the background, then the glass overlay Image
Q-Link groups become Q-Link columns (Bank Direction "Column").
"""

import argparse
import json
import os
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class Obj:
    """An ordered JSON object that may repeat keys (the MPC overlay 'version' quirk)."""

    def __init__(self, *pairs):
        self.pairs = list(pairs)

    def add(self, k, v):
        self.pairs.append((k, v))
        return self


def dump(v, ind=0):
    sp = "  " * ind
    if isinstance(v, Obj):
        if not v.pairs:
            return "{}"
        inner = ",\n".join("%s  %s: %s" % (sp, json.dumps(k), dump(x, ind + 1)) for k, x in v.pairs)
        return "{\n%s\n%s}" % (inner, sp)
    if isinstance(v, list):
        if not v:
            return "[]"
        if all(not isinstance(x, (Obj, list)) for x in v):
            return "[" + ", ".join(dump(x) for x in v) + "]"
        inner = ",\n".join("%s  %s" % (sp, dump(x, ind + 1)) for x in v)
        return "[\n%s\n%s]" % (inner, sp)
    if isinstance(v, float):
        return repr(round(v, 3))
    return json.dumps(v)


def rect(r):
    return " ".join(str(int(round(x))) if abs(x - round(x)) < 1e-6 else "%.1f" % x for x in r)


def image_data(colour="0", image=""):
    return Obj(("version", 1), ("colour", colour), ("image", image))


def background(colour="00000000", image=""):
    return Obj(("version", 1), ("focussed", image_data(colour, image)), ("unfocussed", image_data(colour, image)))


def action(on, handler, handle="Data", extra=""):
    return Obj(("version", 1), ("onAction", on), ("handler", handler), ("handleName", handle), ("additionalData", extra))


def bounds(r, focus="No", show="Show", when="Always"):
    return Obj(("version", 1), ("acceptsHWFocus", focus), ("showWhenDataModelInvalid", show),
               ("whenVisible", when), ("boundsType", "Absolute"), ("bounds", rect(r)))


def entry(name, kind, data, r, remap=None, focus="No", show="Show", when="Always"):
    return Obj(("version", 2),
               ("componentData", Obj(("version", 1), ("name", name), ("type", kind), ("data", data))),
               ("handle remapping", Obj(("version", 1), ("map", [Obj(("key", k), ("value", v)) for k, v in (remap or {}).items()]))),
               ("bounds", bounds(r, focus, show, when)))


def component(actions, children, ignore=False, bg=None):
    return Obj(("version", 2), ("actions", actions), ("backgroundData", bg or background()),
               ("ignoreMousePresses", ignore), ("disableCoarseDataWheel", False), ("componentsData", children))


def focus_entry(r, accent):
    return entry("focus", "Focus", Obj(("version", 1), ("backgroundColour", "14ffffff"), ("outlineColour", accent),
                                       ("backgroundInset", 2.0), ("outlineThickness", 1.5)), r, when="WhenFocussed")


def overlay_defs():
    focus_lost = [action("Focus Lost", "Focus Lost", "Focus Lost")]
    defs = []
    for name, pol in (("knob overlay", "Unipolar"), ("knob overlay bipolar", "Bipolar")):
        data = Obj(("version", 2), ("version", 1), ("actions", focus_lost), ("overlayType", "Knob With Header"),
                   ("scaleType", "Linear"), ("polarityType", pol), ("showMinusSign", True), ("handleName", "Data"))
        defs.append((name, component([], [entry("overlay", "KnobOverlay", data, [0, 0, 1280, 800])], ignore=True,
                                     bg=background("ff1e1d1e"))))
    data = Obj(("version", 1), ("version", 1), ("actions", focus_lost), ("withNumbers", False), ("handleName", "Data"))
    defs.append(("menu overlay", component([], [entry("overlay", "MenuOverlay", data, [0, 0, 1280, 800])], ignore=True,
                                           bg=background("ff1e1d1e"))))
    return defs


def text_style(font, style, size, colour, just, case="Original"):
    return Obj(("version", 1), ("font", Obj(("version", 1), ("name", font), ("style", style), ("height", float(size)))),
               ("colour", colour), ("justification", just), ("case", case))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ui", default=os.path.join(ROOT, "build", "art", "ui.json"))
    ap.add_argument("--params", default=os.path.join(ROOT, "build", "params.json"))
    ap.add_argument("--out", default=os.path.join(ROOT, "skins"))
    ap.add_argument("--accent", default="ffff8a1e", help="focus ring colour AARRGGBB")
    args = ap.parse_args()

    ui = json.load(open(args.ui))
    params = json.load(open(args.params))["params"]
    index = {p["name"]: p["index"] for p in params}
    pinfo = {p["name"]: p for p in params}
    art = os.path.dirname(os.path.abspath(args.ui))
    errors = []

    def pidx(name, where):
        if name not in index:
            errors.append("%s: no parameter named %r (have: %s)" % (where, name, ", ".join(index)))
            return 0
        return index[name]

    defs = overlay_defs()
    def_names = {n for n, _ in defs}
    images = set()
    tabs = []
    qmap = []

    def overlay_for(name, style):
        p = pinfo.get(name, {})
        if p.get("kind") == "choice" and len(p.get("choices", [])) > 4:
            return "menu overlay"
        return "knob overlay bipolar" if style.endswith("_bi") else "knob overlay"

    for t, page in enumerate(ui["pages"]):
        children = []
        images.add(page["background"])
        children.append(entry("background", "Image", Obj(("version", 2), ("imageType", "Regular"), ("colour", "0"),
                                                          ("image", page["background"])), [0, 0, 1280, 628]))
        for w in page["widgets"]:
            kind = w["type"]
            if kind in ("knob", "fader"):
                n = pidx(w["param"], "page %s" % page["name"])
                x, y, fw, fh = w["img"]
                hx, hy, hw, hh = w["hit"]
                drag = "Horizontal" if w.get("drag") == "horizontal" else "Vertical"
                cname = "suo %s %s" % (w["image"][:-4], drag)
                if cname not in def_names:
                    knob = Obj(("version", 3), ("knobType", "FilmStrip"), ("filmStrip", w["image"]),
                               ("numFrames", int(w["frames"])), ("invert", False), ("dragOrientation", drag),
                               ("handleName", "Data"))
                    ov = overlay_for(w["param"], w["style"])
                    acts = [action("Mouse Down", "Q-Link"), action("Double Click", "Show Overlay", "Data", ov),
                            action("Enter Pressed", "Show Overlay", "Data", ov)]
                    defs.append((cname, component(acts, [
                        focus_entry([hx - x - 3, hy - y - 3, hw + 6, hh + 6], args.accent),
                        entry("strip", "Knob", knob, [0, 0, fw, fh])])))
                    def_names.add(cname)
                    images.add(w["image"])
                children.append(entry(w["param"], cname, Obj(("version", 1), ("handleName", "Data")), [x, y, fw, fh],
                                      {"Data": "Parameter %d" % n}, focus="Yes", show="Hide"))
            elif kind == "button":
                n = pidx(w["param"], "page %s" % page["name"])
                x, y, fw, fh = w["img"]
                hx, hy, hw, hh = w["hit"]
                cname = "suo %s %d of %d" % (w["on"][:-7], w["buttonId"], w["numButtons"])
                if cname not in def_names:
                    btn = Obj(("version", 2), ("onImage", w["on"]), ("offImage", w["off"]),
                              ("buttonId", int(w["buttonId"])), ("numButtonsInGroup", int(w["numButtons"])),
                              ("handleName", "Data"), ("gestureBehaviour", "Instant"))
                    ov = overlay_for(w["param"], w["style"])
                    acts = [action("Mouse Down", "Q-Link"), action("Enter Pressed", "Show Overlay", "Data",
                                                                  "menu overlay" if w["numButtons"] > 1 else ov)]
                    defs.append((cname, component(acts, [
                        focus_entry([hx - x - 3, hy - y - 3, hw + 6, hh + 6], args.accent),
                        entry("button", "Button", btn, [0, 0, fw, fh])])))
                    def_names.add(cname)
                    images.update([w["on"], w["off"]])
                children.append(entry(w.get("caption") or w["param"], cname, Obj(("version", 1), ("handleName", "Data")),
                                      [x, y, fw, fh], {"Data": "Parameter %d" % n}, focus="Yes", show="Hide"))
            elif kind == "display":
                tx = w.get("text", {})
                font = tx.get("font", "Nexa")
                for r in w["rows"]:
                    n = pidx(r["param"], "display row")
                    colour = tx.get("dim" if r.get("dim") else "color", "ffffffff")
                    just = {"left": "left", "right": "right", "center": "horizontallyCentred"}[r.get("align", "left")]
                    st = text_style(font, tx.get("style", "Bold"), r.get("size", 20), colour,
                                    just + " verticallyCentred", "Upper Case" if r.get("case") == "upper" else "Original")
                    label = Obj(("version", 1), ("textStyle", st),
                                ("type", "Name" if r.get("show") == "name" else "Value"), ("handleName", "Data"))
                    children.append(entry("display " + r.get("show", "value"), "Label", label, r["rect"],
                                          {"Data": "Parameter %d" % n}))
                images.add(w["glass"])
                children.append(entry("glass", "Image", Obj(("version", 2), ("imageType", "Regular"), ("colour", "0"),
                                                             ("image", w["glass"])), w["rect"]))

        groups = page.get("groups", [])
        tab = Obj(("version", 1), ("tabName", page["name"][:8]), ("fnKeyIndex", t), ("fnKeySubIndex", 0),
                  ("componentDefinition", component([], children, bg=background("ff101010"))),
                  ("qlinkBoundsData", [rect(g["rect"]) for g in groups[:4]]))
        tabs.append(tab)
        ql = {"Q-Link %d" % i: -1 for i in range(1, 17)}
        for c, g in enumerate(groups[:4]):
            for r, name in enumerate(g["controls"][:4]):
                ql["Q-Link %d" % (13 + c - 4 * r)] = pidx(name, "group %d of page %s" % (c, page["name"]))
        qmap.append((t, ql))

    if errors:
        for e in errors:
            print("gen_skin: ERROR " + e, file=sys.stderr)
        sys.exit(1)

    repl = []
    for p in params:
        if p["kind"] == "choice":
            repl.append(Obj(("key", "Parameter %d" % p["index"]), ("value", list(p["choices"]))))
        elif p["kind"] == "bool":
            repl.append(Obj(("key", "Parameter %d" % p["index"]), ("value", ["Off", "On"])))

    tui = Obj(("pageData", Obj(
        ("version", 1),
        ("componentDefinitions", Obj(("version", 2), ("importFiles", []),
                                     ("localComponentDefinitions", [Obj(("key", k), ("value", v)) for k, v in defs]))),
        ("replacementStrings", repl),
        ("info", Obj(("version", 1), ("type", "CompleteDescription"))),
        ("tabs", tabs))))

    program = dict(qmap[0][1]) if qmap else {"Q-Link %d" % i: -1 for i in range(1, 17)}
    qlinks = Obj(("version", 4), ("info", Obj(("version", 1), ("type", "CompleteDescription"))),
                 ("Screen Mode Q-Links", Obj(("version", 4), ("map", [
                     Obj(("Tab", t + 1), ("SubTab", 1), ("Bank Direction", "Column"),
                         ("Q-Links", Obj(*[("Q-Link %d" % i, ql["Q-Link %d" % i]) for i in range(1, 17)])))
                     for t, ql in qmap]))),
                 ("Program Mode Q-Links", Obj(*[("Q-Link %d" % i, program["Q-Link %d" % i]) for i in range(1, 17)])))

    if os.path.isdir(args.out):
        shutil.rmtree(args.out)
    os.makedirs(args.out)
    with open(os.path.join(args.out, "TUI.json"), "w") as f:
        f.write(dump(tui) + "\n")
    with open(os.path.join(args.out, "Q-Links.json"), "w") as f:
        f.write(dump(qlinks) + "\n")
    total = 0
    for fn in sorted(images):
        shutil.copyfile(os.path.join(art, fn), os.path.join(args.out, fn))
        total += os.path.getsize(os.path.join(art, fn))
    print("gen_skin: wrote %s (%d tabs, %d components, %d images, %.1f MB)"
          % (args.out, len(tabs), len(defs), len(images), total / 1e6))


if __name__ == "__main__":
    main()
