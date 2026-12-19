#!/usr/bin/env python3
"""Render Pollywox's photoreal UI assets with Blender and resolve the layout.

    python3 tools/render_art.py [--quick] [--force] [--only NAME ...] [--no-preview]

Reads ui/styles.json and ui/layout.json, works out which assets the layout
needs (one per widget style and panel material, one background per page, one
glass overlay per display), renders only those whose definition changed
(cached by a hash of the style, the light rig and the renderer's source), then:

  build/art/<asset>.png        film strips (frames stacked vertically), on/off
                               images, page backgrounds, display glass
  build/art/ui.json            the resolved layout: every widget with its asset,
                               image rectangle, hit rectangle and frame count;
                               consumed by tools/gen_skin.py (MPC skin) and the
                               native editor
  build/art/preview-<PAGE>.png every page composited with all widgets at their
                               default values, for a quick look

Needs Blender 4.x on PATH (or --blender / $BLENDER) and Pillow.
"""

import argparse
import copy
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))

try:
    from PIL import Image, ImageDraw, ImageFont
except ImportError:
    sys.exit("render_art.py needs Pillow (python3-pil / pip install pillow)")

ART_VERSION = 3      # bump to force every asset to re-render


def load_json(path):
    with open(path) as f:
        return json.load(f)


def deep_merge(base, over):
    out = copy.deepcopy(base)
    for k, v in over.items():
        if isinstance(v, dict) and isinstance(out.get(k), dict):
            out[k] = deep_merge(out[k], v)
        else:
            out[k] = copy.deepcopy(v)
    return out


def resolve_styles(styles):
    """Flatten 'extends' chains in widget and display styles."""
    table = {}
    table.update(styles.get("widgets", {}))
    table.update(styles.get("displays", {}))
    done = {}

    def get(name, depth=0):
        if name in done:
            return done[name]
        if depth > 10:
            raise ValueError("style 'extends' loop at %s" % name)
        st = table[name]
        if "extends" in st:
            st = deep_merge(get(st["extends"], depth + 1), {k: v for k, v in st.items() if k != "extends"})
        done[name] = st
        return st
    return {n: get(n) for n in table}


def source_hash():
    h = hashlib.sha256()
    for base in (os.path.join(ROOT, "blender"),):
        for dirpath, _, files in sorted(os.walk(base)):
            for fn in sorted(files):
                if fn.endswith(".py"):
                    with open(os.path.join(dirpath, fn), "rb") as f:
                        h.update(f.read())
    h.update(str(ART_VERSION).encode())
    return h.hexdigest()[:16]


def job_hash(job, src):
    j = {k: v for k, v in job.items() if k not in ("tmp",)}
    s = json.dumps(j, sort_keys=True) + src
    for key in ("fonts",):
        for p in sorted((job.get(key) or {}).values()):
            if os.path.isfile(p):
                s += "%s:%d" % (p, os.path.getsize(p))
    return hashlib.sha256(s.encode()).hexdigest()[:20]


# ---------------------------------------------------------------------------
# planning
# ---------------------------------------------------------------------------

def plan(styles, layout, quick, text_scale=1.0):
    rs = styles["render"]
    ppm = float(rs.get("pxPerMm", 4.0))
    samples = int(rs.get("quickSamples", 24) if quick else rs.get("samples", 256))
    psamples = int(rs.get("quickSamples", 24) if quick else rs.get("panelSamples", 384))
    frames = int(rs.get("frames", 127))
    resolved = resolve_styles(styles)
    fonts = {k: os.path.join(ROOT, v) for k, v in styles.get("fonts", {}).items()}
    canvas = [int(layout["canvas"]["width"]), int(layout["canvas"]["height"])]
    common = {"ppm": ppm, "render": rs, "lighting": styles["lighting"]}

    jobs = {}
    for page in layout["pages"]:
        pname = page.get("panel", "graphite")
        pstyle = styles["panels"][pname]
        for w in page.get("widgets", []):
            sname = w.get("style")
            if not sname or w["type"] == "display":
                continue
            st = resolved[sname]
            key = "%s-%s" % (sname, pname)
            if key in jobs:
                continue
            kind = st["kind"]
            jobs[key] = dict(common, name=key, kind=kind, style=st, samples=samples,
                             frames=int(st.get("frames", frames)) if kind == "knob" else 1,
                             stripFrames=int(st.get("frames", frames)),
                             ground=pstyle.get("material"))
        for w in page.get("widgets", []):
            if w["type"] != "display":
                continue
            st = resolved[w["style"]]
            key = "glass-%s-%dx%d" % (w["style"], w["rect"][2], w["rect"][3])
            jobs.setdefault(key, dict(common, name=key, kind="glass", style=st, samples=samples,
                                      size=[int(w["rect"][2]), int(w["rect"][3])]))
        key = "page-%s" % page["name"]
        used = {w["style"]: resolved[w["style"]] for w in page.get("widgets", []) if w.get("style")}
        jobs[key] = dict(common, name=key, kind="panel", page=page, panelStyle=pstyle, styles=used,
                         samples=psamples, canvas=canvas, fonts=fonts, textScale=text_scale)
    return jobs, resolved, ppm, frames


# ---------------------------------------------------------------------------
# post-processing
# ---------------------------------------------------------------------------

def clean_alpha(im, fade=8, floor=5):
    """Remove shadow-catcher noise: drop near-zero alpha and fade alpha out at the frame edges,
    so no faint rectangle shows when the image is composited on a light panel."""
    import numpy as np
    from PIL import ImageFilter
    a = np.asarray(im, dtype=np.float32).copy()
    al = a[:, :, 3]
    # Soft shadows are mostly low alpha with Monte Carlo grain: smooth them there only.
    smooth = np.asarray(im.getchannel("A").filter(ImageFilter.MedianFilter(5)).filter(ImageFilter.GaussianBlur(1.2)),
                        dtype=np.float32)
    w_s = np.clip((90.0 - al) / 60.0, 0.0, 1.0)
    al = al * (1.0 - w_s) + smooth * w_s
    al = np.clip((al - floor) * 255.0 / (255.0 - floor), 0, 255)
    h, w = al.shape
    ys = np.minimum(np.arange(h), np.arange(h)[::-1]).astype(np.float32)
    xs = np.minimum(np.arange(w), np.arange(w)[::-1]).astype(np.float32)
    edge = np.minimum(np.clip(ys / fade, 0, 1)[:, None], np.clip(xs / fade, 0, 1)[None, :])
    edge = edge * edge * (3 - 2 * edge)
    a[:, :, 3] = al * edge
    return Image.fromarray(np.round(a).astype(np.uint8), "RGBA")


def load_clean(path):
    return clean_alpha(Image.open(path).convert("RGBA"))


def stack(frames, out):
    imgs = [load_clean(p) for p in frames]
    w, h = imgs[0].size
    strip = Image.new("RGBA", (w, h * len(imgs)))
    for i, im in enumerate(imgs):
        strip.paste(im, (0, i * h))
    strip.save(out, optimize=True)
    return w, h


def fader_strip(cap_path, style, meta, frames, out):
    cap = load_clean(cap_path)
    cw, ch = cap.size
    travel = int(round(float(style.get("travel", 250))))
    vertical = style.get("orientation", "vertical") == "vertical"
    fw, fh = (cw, ch + travel) if vertical else (cw + travel, ch)
    strip = Image.new("RGBA", (fw, fh * frames))
    for i in range(frames):
        v = i / (frames - 1)
        off = int(round(travel * (1.0 - v))) if vertical else int(round(travel * v))
        frame = Image.new("RGBA", (fw, fh))
        frame.alpha_composite(cap, (0, off) if vertical else (off, 0))
        strip.paste(frame, (0, i * fh))
    strip.save(out, optimize=True)
    ax, ay = meta["anchor"]
    anchor = (ax, ay + travel / 2.0) if vertical else (ax + travel / 2.0, ay)
    return fw, fh, anchor


def postprocess(jobs, metas, outdir, frames_default):
    assets = {}
    for key, meta in metas.items():
        job = jobs[key]
        kind = job["kind"]
        if kind == "knob":
            out = os.path.join(outdir, key + ".png")
            w, h = stack(meta["frames"], out)
            assets[key] = {"kind": kind, "file": key + ".png", "frames": len(meta["frames"]),
                           "frameWidth": w, "frameHeight": h, "anchor": meta["anchor"], "size": meta["size"]}
        elif kind == "fader":
            out = os.path.join(outdir, key + ".png")
            n = int(job.get("stripFrames", frames_default))
            w, h, anchor = fader_strip(meta["frames"][0], job["style"], meta, n, out)
            load_clean(meta["frames"][0]).save(os.path.join(outdir, key + "-cap.png"), optimize=True)
            assets[key] = {"kind": kind, "file": key + ".png", "frames": n, "frameWidth": w, "frameHeight": h,
                           "anchor": list(anchor), "size": meta["size"], "cap": key + "-cap.png",
                           "capAnchor": meta["anchor"], "capFrame": [meta["frameWidth"], meta["frameHeight"]], "travel": float(job["style"].get("travel", 250)),
                           "vertical": job["style"].get("orientation", "vertical") == "vertical"}
        elif kind in ("button", "toggle"):
            files = []
            for state, src in zip(("off", "on"), meta["frames"]):
                fn = "%s-%s.png" % (key, state)
                load_clean(src).save(os.path.join(outdir, fn), optimize=True)
                files.append(fn)
            assets[key] = {"kind": kind, "off": files[0], "on": files[1], "frameWidth": meta["frameWidth"],
                           "frameHeight": meta["frameHeight"], "anchor": meta["anchor"], "size": meta["size"],
                           "capCenter": meta.get("capCenter", [0, 0])}
        elif kind == "panel":
            fn = key + ".png"
            Image.open(meta["frames"][0]).convert("RGB").save(os.path.join(outdir, fn), optimize=True)
            shutil.copyfile(meta["mask"], os.path.join(outdir, key + "-mask.png"))
            assets[key] = {"kind": kind, "file": fn}
        elif kind == "glass":
            fn = key + ".png"
            Image.open(meta["frames"][0]).convert("RGBA").save(os.path.join(outdir, fn), optimize=True)
            assets[key] = {"kind": kind, "file": fn}
    return assets


# ---------------------------------------------------------------------------
# resolved layout for the skin generator and the native editor
# ---------------------------------------------------------------------------

def resolve_layout(layout, resolved, assets, ppm, text_scale=1.0):
    pages = []
    for page in layout["pages"]:
        pname = page.get("panel", "graphite")
        out_widgets = []
        for w in page.get("widgets", []):
            t = w["type"]
            st = resolved.get(w.get("style"), {})
            x, y = float(w.get("x", 0)), float(w.get("y", 0))
            if t == "display":
                rx, ry, rw, rh = w["rect"]
                rows = []
                for r in w.get("rows", []):
                    a, b, c, d = r["rect"]
                    rr = dict(r)
                    size = float(r.get("size", 20)) * text_scale
                    # grow the row around its centre to fit the scaled text, staying inside the screen
                    h = max(d, size * 1.2)
                    top = max(0.0, min(b + d / 2.0 - h / 2.0, rh - h))
                    h = min(h, rh)
                    rr["size"] = round(size, 1)
                    rr["rect"] = [rx + a, round(ry + top, 1), c, round(h, 1)]
                    rows.append(rr)
                out_widgets.append({"type": "display", "rect": [rx, ry, rw, rh],
                                    "glass": "glass-%s-%dx%d.png" % (w["style"], rw, rh),
                                    "text": st.get("text", {}), "rows": rows})
                continue
            a = assets.get("%s-%s" % (w["style"], pname))
            if a is None:
                continue
            ax, ay = a["anchor"]
            img = [round(x - ax), round(y - ay), a["frameWidth"], a["frameHeight"]]
            base = {"type": t, "param": w["param"], "style": w["style"]}
            if t == "knob":
                D = a["size"][0]
                out_widgets.append(dict(base, image=a["file"], frames=a["frames"], img=img,
                                        hit=[round(x - D / 2), round(y - D / 2), round(D), round(D)],
                                        drag="vertical"))
            elif t == "fader":
                cw, cl = a["size"]
                tr = a["travel"]
                if a["vertical"]:
                    hit = [round(x - cw / 2), round(y - tr / 2 - cl / 2), round(cw), round(tr + cl)]
                else:
                    hit = [round(x - tr / 2 - cw / 2), round(y - cl / 2), round(tr + cw), round(cl)]
                out_widgets.append(dict(base, image=a["file"], frames=a["frames"], img=img, hit=hit,
                                        drag="vertical" if a["vertical"] else "horizontal", travel=tr,
                                        cap=a["cap"], capAnchor=a["capAnchor"], center=[x, y]))
            elif t in ("button", "toggle"):
                fw, fh = a["size"]
                out_widgets.append(dict(base, type="button", on=a["on"], off=a["off"], img=img,
                                        hit=[round(x - fw / 2), round(y - fh / 2), round(fw), round(fh)],
                                        buttonId=1, numButtons=1))
            elif t == "radio":
                n = len(w.get("labels", []))
                dx = float(w.get("dx", a["size"][0] + 8))
                fw, fh = a["size"]
                for i in range(n):
                    bx = x + i * dx
                    out_widgets.append(dict(base, type="button", on=a["on"], off=a["off"],
                                            img=[round(bx - ax), round(y - ay), a["frameWidth"], a["frameHeight"]],
                                            hit=[round(bx - fw / 2), round(y - fh / 2), round(fw), round(fh)],
                                            buttonId=i, numButtons=n, caption=w["labels"][i]))
        pages.append({"name": page["name"], "background": "page-%s.png" % page["name"],
                      "groups": page.get("groups", []), "widgets": out_widgets})
    return {"canvas": layout["canvas"], "pxPerMm": ppm, "textScale": text_scale, "pages": pages}


def preview(ui, outdir, defaults):
    """Composite each page with all widgets at their default values."""
    font = None
    for p in ("art/fonts/Lato-Bold.ttf",):
        try:
            font = ImageFont.truetype(os.path.join(ROOT, p), 40)
        except OSError:
            pass
    for page in ui["pages"]:
        if not os.path.isfile(os.path.join(outdir, page["background"])):
            continue
        bg = Image.open(os.path.join(outdir, page["background"])).convert("RGBA")
        cache = {}

        def img(fn):
            if fn not in cache:
                cache[fn] = Image.open(os.path.join(outdir, fn)).convert("RGBA")
            return cache[fn]
        for w in page["widgets"]:
            if w["type"] in ("knob", "fader"):
                v = defaults.get(w["param"], 0.5)
                i = int(round(v * (w["frames"] - 1)))
                x, y, fw, fh = w["img"]
                fr = img(w["image"]).crop((0, i * fh, fw, (i + 1) * fh))
                bg.alpha_composite(fr, (x, y))
            elif w["type"] == "button":
                v = defaults.get(w["param"], 0.0)
                n = max(2, w["numButtons"])
                step = int(round(v * (n - 1)))
                lit = step == w["buttonId"]
                x, y, fw, fh = w["img"]
                bg.alpha_composite(img(w["on"] if lit else w["off"]), (x, y))
            elif w["type"] == "display":
                x, y, ww, hh = w["rect"]
                d = ImageDraw.Draw(bg)
                col = w["text"].get("color", "ffffa040")
                rgba = (int(col[2:4], 16), int(col[4:6], 16), int(col[6:8], 16), int(col[0:2], 16))
                for r in w["rows"]:
                    rx, ry, rw, rh = r["rect"]
                    txt = r["param"].upper() if r.get("show") == "name" else "1234"
                    if font is not None:
                        f = font.font_variant(size=int(r.get("size", 20) * 0.9))
                        anchor = "rm" if r.get("align") == "right" else "lm"
                        px = rx + rw if r.get("align") == "right" else rx
                        d.text((px, ry + rh / 2), txt, font=f, fill=rgba, anchor=anchor)
                g = img(w["glass"])
                bg.alpha_composite(g, (int(x), int(y)))
        bg.convert("RGB").save(os.path.join(outdir, "preview-%s.png" % page["name"]))


# ---------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--styles", default=os.path.join(ROOT, "ui", "styles.json"))
    ap.add_argument("--layout", default=os.path.join(ROOT, "ui", "layout.json"))
    ap.add_argument("--out", default=os.path.join(ROOT, "build", "art"))
    ap.add_argument("--params", default=os.path.join(ROOT, "build", "params.json"),
                    help="params.json from the SDK build, for preview default values")
    ap.add_argument("--quick", action="store_true", help="few samples, for fast iteration")
    ap.add_argument("--force", action="store_true", help="re-render everything")
    ap.add_argument("--only", nargs="*", help="re-render just these assets (names as printed)")
    ap.add_argument("--no-preview", action="store_true")
    ap.add_argument("--blender", default=os.environ.get("BLENDER", "blender"))
    ap.add_argument("--text-scale", type=float, default=None,
                    help="multiply every text size (default: textScale in layout.json, else 1.0)")
    args = ap.parse_args()

    styles = load_json(args.styles)
    layout = load_json(args.layout)
    text_scale = args.text_scale if args.text_scale else float(layout.get("textScale", 1.0))
    print("render_art: text scale %.2f" % text_scale)
    jobs, resolved, ppm, frames = plan(styles, layout, args.quick, text_scale)
    outdir = args.out
    tmp = os.path.join(outdir, "tmp")
    os.makedirs(tmp, exist_ok=True)
    cache_path = os.path.join(outdir, "cache.json")
    cache = load_json(cache_path) if os.path.isfile(cache_path) else {}
    src = source_hash()

    todo = []
    hashes = {}
    for key, job in jobs.items():
        job["tmp"] = os.path.join(tmp, key)
        hashes[key] = job_hash(job, src) + ("q" if args.quick else "")
        fresh = cache.get(key) == hashes[key] and os.path.isfile(os.path.join(job["tmp"], "meta.json"))
        # a full-quality cache entry also satisfies a --quick run
        if args.quick and cache.get(key) == hashes[key][:-1] and os.path.isfile(os.path.join(job["tmp"], "meta.json")):
            fresh = True
        if args.only is not None:
            selected = key in args.only
        else:
            selected = args.force or not fresh
        if selected:
            todo.append(job)

    print("render_art: %d assets, %d to render%s" % (len(jobs), len(todo), " (quick)" if args.quick else ""))
    if todo:
        for job in todo:
            print("  - %s" % job["name"])
        jobs_path = os.path.join(tmp, "jobs.json")
        with open(jobs_path, "w") as f:
            json.dump(todo, f, indent=1)
        t = time.time()
        cmd = [args.blender, "-b", "--factory-startup", "-noaudio", "-P",
               os.path.join(ROOT, "blender", "render_jobs.py"), "--", jobs_path]
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        log = []
        for line in proc.stdout:
            log.append(line)
            if line.startswith("[art]") or "Error" in line or "Traceback" in line:
                print("  " + line.rstrip(), flush=True)
        rc = proc.wait()
        with open(os.path.join(tmp, "blender.log"), "w") as f:
            f.writelines(log)
        if rc != 0:
            print("".join(log[-40:]))
            sys.exit("render_art: Blender failed (full log: %s)" % os.path.join(tmp, "blender.log"))
        print("render_art: Blender finished in %.0f s" % (time.time() - t))
        for job in todo:
            cache[job["name"]] = hashes[job["name"]]
        with open(cache_path, "w") as f:
            json.dump(cache, f, indent=1)

    metas = {k: load_json(os.path.join(j["tmp"], "meta.json")) for k, j in jobs.items()
             if os.path.isfile(os.path.join(j["tmp"], "meta.json"))}
    missing = sorted(set(jobs) - set(metas))
    if missing:
        print("render_art: not rendered yet: %s" % ", ".join(missing))
    assets = postprocess(jobs, metas, outdir, frames)
    ui = resolve_layout(layout, resolved, assets, ppm, text_scale)
    ui["assets"] = assets
    with open(os.path.join(outdir, "ui.json"), "w") as f:
        json.dump(ui, f, indent=1)

    if not args.no_preview:
        defaults = {}
        if os.path.isfile(args.params):
            defaults = {p["name"]: p["default"] for p in load_json(args.params)["params"]}
        preview(ui, outdir, defaults)
        print("render_art: previews in %s" % outdir)
    print("render_art: wrote %s" % os.path.join(outdir, "ui.json"))


if __name__ == "__main__":
    main()
