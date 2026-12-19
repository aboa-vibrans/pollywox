"""Widget renderers: knobs, fader caps, buttons, toggle switches.

Each render_* function builds the widget at the origin (its footprint centre),
adds a shadow catcher at panel level, renders one or more frames into
job['tmp'] and returns metadata: frame size, anchor (the widget centre inside
the frame, in pixels from the top-left) and the frame files.
"""

import math
import os

import bpy
import bmesh
from mathutils import Vector

from . import common as C
from . import materials as M


# ---------------------------------------------------------------------------
# helpers
# ---------------------------------------------------------------------------

def _pads(job, height_mm, extent_px):
    """Asymmetric padding: a little on the lit side, the shadow length on the far side."""
    ppm = job['ppm']
    light = job['lighting']
    L = C.shadow_length_mm(height_mm, light) * ppm
    az = math.radians(float(light.get('sunAzimuth', 135)) + 180.0)
    dx, dy = math.cos(az) * L, -math.sin(az) * L        # shadow offset in image space (y down)
    pen = height_mm * math.tan(math.radians(float(light.get('sunAngle', 8)))) * ppm
    base = 4 + int(math.ceil(0.5 * pen))
    left = base + int(math.ceil(max(0.0, -dx) + pen))
    right = base + int(math.ceil(max(0.0, dx) + pen))
    top = base + int(math.ceil(max(0.0, -dy) + pen))
    bottom = base + int(math.ceil(max(0.0, dy) + pen))
    return left, top, right, bottom


def _frame_setup(job, w_px, h_px, pads, samples=None):
    """Scene, camera, lights, ground for a widget whose footprint is w x h pixels."""
    ppm = job['ppm']
    left, top, right, bottom = pads
    W = int(w_px + left + right)
    H = int(h_px + top + bottom)
    C.setup_render(job['render'], W, H, samples or job['samples'], transparent=True)
    cx = (right - left) / 2.0 / ppm
    cy = -(bottom - top) / 2.0 / ppm
    C.add_camera(cx, cy, W, H, ppm)
    C.add_lighting(job['lighting'])
    ground = M.simple("ground", job.get('ground') or {"preset": "plastic", "color": "#303030", "roughness": 0.5})
    C.shadow_catcher(max(W, H) * 3.0 / ppm, ground)
    anchor = (left + w_px / 2.0, top + h_px / 2.0)
    return W, H, anchor


def _paint_mix(nb, base_shader, mask, paint_spec, normal=None):
    paint = M.principled(nb, dict({"preset": "ink"}, **paint_spec), normal=normal)
    return nb.mix_shader(mask, base_shader, paint)


def _line_mask(nb, co, half_w, r0, r1, aa=0.04):
    """Mask for a radial line along +Y in object space, |x| < half_w, r0 < y < r1."""
    x, y, _ = nb.xyz(co)
    ax = nb.math('ABSOLUTE', x)
    across = nb.math('SUBTRACT', 1.0, nb.smoothstep(half_w - aa, half_w + aa, ax))
    start = nb.smoothstep(r0 - aa, r0 + aa, y)
    end = nb.math('SUBTRACT', 1.0, nb.smoothstep(r1 - aa, r1 + aa, y))
    return nb.math('MULTIPLY', nb.math('MULTIPLY', across, start), end)


def _dot_mask(nb, co, cy, radius, aa=0.04):
    x, y, _ = nb.xyz(co)
    d = nb.vmath('LENGTH', nb.combine(x, nb.math('SUBTRACT', y, cy), 0.0))
    return nb.math('SUBTRACT', 1.0, nb.smoothstep(radius - aa, radius + aa, d))


def _pointer_mask(nb, co, ptr, r_surface, R, ppm):
    kind = ptr.get('type', 'line')
    half_w = 0.5 * float(ptr.get('width', 0.1)) * R
    r0 = float(ptr.get('from', 0.2)) * r_surface
    r1 = float(ptr.get('to', 0.95)) * r_surface
    if kind == 'dot':
        return _dot_mask(nb, co, 0.5 * (r0 + r1), half_w * 1.4)
    return _line_mask(nb, co, half_w, r0, r1)


# ---------------------------------------------------------------------------
# knob
# ---------------------------------------------------------------------------

def _knob_materials(style, R, r_top, r_body, r_skirt, ppm):
    ptr = style.get('pointer') or {}
    on = ptr.get('on', 'top')
    body = style.get('body') or {}
    top = style.get('top') or {}
    skirt = style.get('skirt')
    mats = []

    # 0: skirt
    sk_spec = (skirt or {}).get('material') or body.get('material') or {}
    m, nb = M.new_material("knob_skirt")
    shader = M.principled(nb, sk_spec, normal=M.micro_bump(nb, sk_spec))
    if skirt and 'skirt' in on:
        mask = _line_mask(nb, nb.obj_coords(), 0.5 * float(ptr.get('width', 0.1)) * R, r_body * 0.9, r_skirt * 0.97)
        shader = _paint_mix(nb, shader, mask, {"color": ptr.get('color', '#ffffff'), "roughness": 0.5})
    nb.output(shader)
    mats.append(m)

    # 1: body side, knurled
    b_spec = body.get('material') or {}
    m, nb = M.new_material("knob_body")
    knurl = int(body.get('knurl', 0))
    height = None
    if knurl > 0:
        x, y, _ = nb.xyz(nb.obj_coords())
        ang = nb.math('ARCTAN2', y, x)
        wave = nb.math('COSINE', nb.math('MULTIPLY', ang, float(knurl)))
        height = nb.smoothstep(-0.6, 0.6, wave)
    normal = M.micro_bump(nb, b_spec, extra_height=height, distance=0.12 * float(body.get('knurlDepth', 0.6)))
    nb.output(M.principled(nb, b_spec, normal=normal))
    mats.append(m)

    # 2: top face (optional metal cap insert + pointer)
    m, nb = M.new_material("knob_top")
    co = nb.obj_coords()
    shader = M.principled(nb, b_spec, normal=M.micro_bump(nb, b_spec))
    cap = float(top.get('cap', 0.0))
    if cap > 0:
        c_spec = top.get('capMaterial') or {"preset": "aluminium"}
        rc = r_top * cap
        x, y, _ = nb.xyz(co)
        r = nb.vmath('LENGTH', nb.combine(x, y, 0.0))
        inside = nb.math('SUBTRACT', 1.0, nb.smoothstep(rc - 0.03, rc + 0.03, r))
        # a fine dark seam around the insert
        seam = nb.math('SUBTRACT', 1.0, nb.smoothstep(0.0, 0.12, nb.math('ABSOLUTE', nb.math('SUBTRACT', r, rc))))
        cap_shader = M.principled(nb, c_spec, normal=M.micro_bump(nb, c_spec))
        shader = nb.mix_shader(inside, shader, cap_shader)
        dark = M.principled(nb, {"preset": "plastic", "color": "#050505", "roughness": 0.6})
        shader = nb.mix_shader(nb.math('MULTIPLY', seam, 0.85), shader, dark)
    if 'top' in on:
        mask = _pointer_mask(nb, co, ptr, r_top, R, ppm)
        if ptr.get('type') == 'groove':
            dark = M.principled(nb, {"preset": "plastic", "color": "#060606", "roughness": 0.7})
            shader = nb.mix_shader(mask, shader, dark)
        else:
            shader = _paint_mix(nb, shader, mask, {"color": ptr.get('color', '#ffffff'), "roughness": 0.45})
    nb.output(shader)
    mats.append(m)
    return mats


def _assign_knob_zones(obj, z_skirt, has_skirt):
    me = obj.data
    for p in me.polygons:
        c = p.center
        if has_skirt and c.z <= z_skirt + 1e-3:
            p.material_index = 0
        elif p.normal.z > 0.55:
            p.material_index = 2
        else:
            p.material_index = 1


def _chickenhead_outline(R, steps=48):
    """Convex hull of a back circle and a small tip circle: the classic chicken-head shape."""
    pts = []
    for (cy, rad) in ((-0.14 * R, 0.64 * R), (0.84 * R, 0.13 * R)):
        for i in range(steps):
            a = 2 * math.pi * i / steps
            pts.append((rad * math.cos(a), cy + rad * math.sin(a)))
    pts = sorted(set(pts))

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])
    lower, upper = [], []
    for p in pts:
        while len(lower) >= 2 and cross(lower[-2], lower[-1], p) <= 0:
            lower.pop()
        lower.append(p)
    for p in reversed(pts):
        while len(upper) >= 2 and cross(upper[-2], upper[-1], p) <= 0:
            upper.pop()
        upper.append(p)
    return lower[:-1] + upper[:-1]


def _tapered_prism(name, outline, z0, z1, taper, materials):
    bm = bmesh.new()
    bot = [bm.verts.new((x, y, z0)) for (x, y) in outline]
    top = [bm.verts.new((x * taper, y * taper, z1)) for (x, y) in outline]
    n = len(outline)
    bm.faces.new(list(reversed(bot)))
    bm.faces.new(top)
    for i in range(n):
        j = (i + 1) % n
        bm.faces.new([bot[i], bot[j], top[j], top[i]])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    return C.mesh_object(name, bm, materials=materials)


def render_knob(job):
    style = job['style']
    ppm = job['ppm']
    D = float(style['diameter'])
    R = D / 2.0 / ppm
    H = float(style.get('height', 10.0))
    skirt = style.get('skirt')
    body = style.get('body') or {}
    top = style.get('top') or {}
    frames = int(job.get('frames', 127))
    sweep = float(style.get('sweep', 300.0))

    pads = _pads(job, H, D)
    W, Hpx, anchor = _frame_setup(job, D, D, pads)

    r_skirt = R * float((skirt or {}).get('ratio', 1.0)) if skirt else 0.0
    h_skirt = float((skirt or {}).get('height', 0.0)) if skirt else 0.0
    r_body = R * float(body.get('ratio', 1.0))
    taper = float(body.get('taper', 0.92))
    r_top = r_body * taper
    fil = float(top.get('fillet', 1.0))
    dish = float(top.get('dish', 0.0))

    mats = _knob_materials(style, R, r_top, r_body, r_skirt, ppm)
    parts = []
    if style.get('chickenhead'):
        if skirt:
            sk = C.lathe("skirt", C.rounded_profile(
                [(0, 0), (r_skirt, 0), (r_skirt, h_skirt), (0, h_skirt)], [0, 0, 0.6, 0]), materials=mats)
            for p in sk.data.polygons:
                p.material_index = 0
            parts.append(sk)
        outline = _chickenhead_outline(R)
        head = _tapered_prism("head", outline, h_skirt, H, taper, mats)
        bev = head.modifiers.new("bevel", 'BEVEL')
        bev.width = fil
        bev.segments = 6
        bev.limit_method = 'ANGLE'
        bev.angle_limit = math.radians(40)
        C.shade_smooth(head, 50)
        for p in head.data.polygons:
            p.material_index = 2 if p.normal.z > 0.55 else 1
        # bevelled faces inherit the index of the face they came from; the top keeps the paint
        parts.append(head)
    else:
        prof = [(0.0, 0.0)]
        radii = [0.0]
        if skirt:
            e = min(0.45, h_skirt * 0.35)
            prof += [(r_skirt, 0.0), (r_skirt, h_skirt - e), (r_skirt - e, h_skirt), (r_body, h_skirt)]
            radii += [0.0, 0.0, 0.0, 0.25]
        else:
            prof += [(r_body, 0.0)]
            radii += [0.0]
        prof += [(r_top, H)]
        radii += [fil]
        # concave dish towards the centre
        n_dish = 8
        for i in range(1, n_dish + 1):
            rr = r_top * (1.0 - i / n_dish) * 0.98
            t = rr / r_top
            prof.append((rr, H - dish * (1.0 - t * t)))
            radii.append(0.0)
        prof[-1] = (0.0, prof[-1][1])
        prof = C.rounded_profile(prof, radii, steps=8)
        obj = C.lathe("knob", prof, segments=160, materials=mats, smooth_angle=32.0)
        _assign_knob_zones(obj, h_skirt, bool(skirt))
        parts.append(obj)

    # The pivot that rotates every part together.
    pivot = bpy.data.objects.new("pivot", None)
    C.link(pivot)
    for p in parts:
        p.parent = pivot

    files = []
    for i in range(frames):
        v = i / (frames - 1) if frames > 1 else 0.0
        pivot.rotation_euler = (0.0, 0.0, math.radians(sweep / 2.0 - sweep * v))
        path = os.path.join(job['tmp'], "f%04d.png" % i)
        C.render_to(path)
        files.append(path)
        if i % 16 == 0:
            print("[art]   %s frame %d/%d" % (job['name'], i + 1, frames), flush=True)
    return {"frameWidth": W, "frameHeight": Hpx, "anchor": anchor, "frames": files, "size": [D, D]}


# ---------------------------------------------------------------------------
# fader cap (rendered once; the strip is composed by moving it)
# ---------------------------------------------------------------------------

def render_fader(job):
    style = job['style']
    ppm = job['ppm']
    cap = style.get('cap') or {}
    cw = float(cap.get('width', 44))
    cl = float(cap.get('length', 70))
    ch = float(cap.get('height', 8.0))
    vertical = style.get('orientation', 'vertical') == 'vertical'

    pads = _pads(job, ch, max(cw, cl))
    if vertical:
        W, Hpx, anchor = _frame_setup(job, cw, cl, pads)
    else:
        W, Hpx, anchor = _frame_setup(job, cl, cw, pads)

    w, l = cw / ppm, cl / ppm
    spec = cap.get('material') or {"preset": "plastic"}
    m, nb = M.new_material("cap")
    co = nb.obj_coords()
    x, y, z = nb.xyz(co)
    # Ridges across the travel direction on the top, plus a gentle concave dish.
    ridges = int(cap.get('ridges', 0))
    height = None
    if ridges > 0:
        freq = math.pi * ridges / (l * 0.5)
        wave = nb.math('COSINE', nb.math('MULTIPLY', y, freq))
        height = nb.math('MULTIPLY', nb.smoothstep(-0.2, 0.9, wave), float(cap.get('ridgeDepth', 0.3)))
    dish = nb.math('MULTIPLY', nb.math('POWER', nb.math('DIVIDE', y, l * 0.5), 2.0), 0.6)
    height = dish if height is None else nb.math('ADD', height, dish)
    normal = M.micro_bump(nb, spec, tangent='x', extra_height=height, distance=0.6)
    shader = M.principled(nb, spec, tangent='x', normal=normal)
    line = style.get('line') or {}
    if line:
        half = 0.5 * float(line.get('width', 0.06)) * l
        ay = nb.math('ABSOLUTE', y)
        mask = nb.math('SUBTRACT', 1.0, nb.smoothstep(half - 0.04, half + 0.04, ay))
        top_only = nb.smoothstep(ch * 0.6, ch * 0.8, z)
        shader = _paint_mix(nb, shader, nb.math('MULTIPLY', mask, top_only), {"color": line.get('color', '#ffffff'), "roughness": 0.45})
    nb.output(shader)

    # Lofted cap: wide base, narrower rounded top.
    bm = bmesh.new()
    rings = []
    levels = [(0.0, 1.0, 1.0), (ch * 0.35, 1.0, 1.0), (ch, 0.86, 0.9)]
    for (zz, sx, sy) in levels:
        pts = C.rounded_rect_points(w * sx, l * sy, min(w, l) * 0.18, 6)
        rings.append([bm.verts.new((px, py, zz)) for (px, py) in pts])
    n = len(rings[0])
    bm.faces.new(list(reversed(rings[0])))
    bm.faces.new(rings[-1])
    for a, b in zip(rings[:-1], rings[1:]):
        for i in range(n):
            j = (i + 1) % n
            bm.faces.new([a[i], a[j], b[j], b[i]])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    obj = C.mesh_object("cap", bm, materials=[m])
    bev = obj.modifiers.new("bevel", 'BEVEL')
    bev.width = min(1.2, ch * 0.18)
    bev.segments = 5
    bev.limit_method = 'ANGLE'
    bev.angle_limit = math.radians(30)
    C.shade_smooth(obj, 45)
    if not vertical:
        obj.rotation_euler.z = math.radians(90)

    path = os.path.join(job['tmp'], "cap.png")
    C.render_to(path)
    return {"frameWidth": W, "frameHeight": Hpx, "anchor": anchor, "frames": [path],
            "size": [cw, cl] if vertical else [cl, cw]}


# ---------------------------------------------------------------------------
# push buttons (off / on)
# ---------------------------------------------------------------------------

def _halo(name, radius_mm, z, color, strength):
    """Additive-looking glow: an emissive disc that fades to transparent."""
    m, nb = M.new_material(name)
    co = nb.obj_coords()
    x, y, _ = nb.xyz(co)
    d = nb.math('DIVIDE', nb.vmath('LENGTH', nb.combine(x, y, 0.0)), radius_mm)
    fall = nb.math('POWER', nb.math('SUBTRACT', 1.0, nb.math('MINIMUM', d, 1.0)), 2.2)
    e = nb.node('ShaderNodeEmission')
    nb.set(e.inputs['Color'], C.hex_to_rgb(color))
    e.inputs['Strength'].default_value = strength
    t = nb.node('ShaderNodeBsdfTransparent')
    nb.output(nb.mix_shader(nb.math('MULTIPLY', fall, 0.85), t.outputs[0], e.outputs[0]))
    bm = bmesh.new()
    bmesh.ops.create_circle(bm, cap_ends=True, segments=48, radius=radius_mm)
    obj = C.mesh_object(name, bm, materials=[m])
    obj.location.z = z
    obj.visible_shadow = False
    return obj


def render_button(job):
    style = job['style']
    ppm = job['ppm']
    bw = float(style.get('width', 56))
    bh = float(style.get('height', 40))
    cap_h = float(style.get('capHeight', 4.0))
    led = style.get('led') or {}
    led_pos = led.get('position', 'none')
    led_size = float(led.get('size', 8))
    led_gap = float(led.get('gap', 8))

    foot_w, foot_h = bw, bh
    cap_offset_px = 0.0
    if led_pos == 'top':
        foot_h = bh + led_gap + led_size
        cap_offset_px = (led_gap + led_size) / 2.0          # cap centre is below the footprint centre
    pads = _pads(job, cap_h, max(foot_w, foot_h))
    W, Hpx, anchor = _frame_setup(job, foot_w, foot_h, pads)

    w, h = bw / ppm, bh / ppm
    radius = float(style.get('radius', 0.2)) * min(w, h)
    cap_y = -cap_offset_px / ppm
    spec = style.get('material') or {"preset": "rubber"}

    # The dark gap the cap sits in.
    gap = C.rounded_box("gap", w + 1.0, h + 1.0, 0.05, radius + 0.5, z0=0.0,
                        materials=[M.simple("gapmat", {"preset": "rubber", "color": "#050505", "roughness": 0.8})])
    gap.location.y = cap_y

    files = []
    for state in ("off", "on"):
        lit = state == "on"
        # rebuild the variable parts per state
        for ob in [o for o in bpy.data.objects if o.name.startswith(("cap", "led", "halo"))]:
            bpy.data.objects.remove(ob, do_unlink=True)
        if spec.get('preset') == 'translucent':
            m, nb = M.new_material("capmat_" + state)
            s2 = dict(spec)
            if lit and led_pos == 'inside':
                s2['emission'] = led.get('color', '#ff8a1e')
                s2['emissionStrength'] = 2.2 * float(led.get('glow', 1.0))
            nb.output(M.principled(nb, s2, normal=M.micro_bump(nb, s2)))
            mat = m
        else:
            mat = M.simple("capmat_" + state, spec)
        press = float(style.get('pressDepth', 0.8)) if lit else 0.0
        cap = C.rounded_box("cap", w, h, cap_h - press, radius, bevel=float(style.get('bevel', min(0.9, cap_h * 0.22))), materials=[mat])
        cap.location.y = cap_y
        if led_pos == 'top':
            lr = led_size / 2.0 / ppm
            ly = cap_y + h / 2.0 + (led_gap + led_size / 2.0) / ppm
            if lit:
                lm = M.emission("ledmat", led.get('color', '#ff9a2a'), 6.0)
            else:
                lm = M.simple("ledmat", {"preset": "bakelite", "color": led.get('offColor', '#301a08'), "roughness": 0.12})
            bm = bmesh.new()
            bmesh.ops.create_uvsphere(bm, u_segments=32, v_segments=16, radius=lr)
            for v in bm.verts:
                v.co.z = max(0.0, v.co.z) * 0.55
            dome = C.mesh_object("led", bm, smooth_angle=80, materials=[lm])
            dome.location.y = ly
            ring = C.lathe("ledring", [(lr * 0.98, 0.0), (lr * 1.35, 0.0), (lr * 1.35, 0.25), (lr * 0.98, 0.3)],
                           segments=48, materials=[M.simple("ledringmat", {"preset": "chrome", "color": "#b0b3b8"})])
            ring.name = "ledring"
            ring.location.y = ly
            if lit:
                _halo("halo", lr * 3.2, 1.2, led.get('color', '#ff9a2a'), 2.5 * float(led.get('glow', 1.0)))
                bpy.data.objects["halo"].location.y = ly
        elif led_pos == 'inside' and lit:
            hal = _halo("halo", max(w, h) * 0.85, cap_h + 0.2, led.get('color', '#ff8a1e'), 0.9 * float(led.get('glow', 1.0)))
            hal.location.y = cap_y
        path = os.path.join(job['tmp'], "%s.png" % state)
        C.render_to(path)
        files.append(path)
    return {"frameWidth": W, "frameHeight": Hpx, "anchor": anchor, "frames": files, "size": [foot_w, foot_h],
            "capCenter": [0.0, cap_offset_px]}


# ---------------------------------------------------------------------------
# bat toggle switch (off = lever down, on = lever up)
# ---------------------------------------------------------------------------

def render_toggle(job):
    style = job['style']
    ppm = job['ppm']
    tw = float(style.get('width', 44))
    th = float(style.get('height', 76))
    bat = style.get('bat') or {}
    nut = style.get('nut') or {}
    L = float(bat.get('length', 13.0))
    ang = math.radians(float(bat.get('angle', 24)))
    pads = _pads(job, L * math.cos(ang) + 3.0, max(tw, th))
    W, Hpx, anchor = _frame_setup(job, tw, th, pads)

    chrome = M.simple("bat", bat.get('material') or {"preset": "chrome"})
    nut_m = M.simple("nut", nut.get('material') or {"preset": "chrome"})
    nd = float(nut.get('diameter', 11.0)) / 2.0

    # washer, hex nut, threaded bushing
    C.lathe("washer", [(0, 0), (nd * 1.25, 0), (nd * 1.25, 0.5), (0, 0.5)], segments=64, materials=[nut_m])
    bm = bmesh.new()
    bmesh.ops.create_circle(bm, cap_ends=True, segments=6, radius=nd)
    ext = bmesh.ops.extrude_face_region(bm, geom=bm.faces[:])
    for v in [e for e in ext['geom'] if isinstance(e, bmesh.types.BMVert)]:
        v.co.z += 2.4
    for v in bm.verts:
        v.co.z += 0.5
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    hexo = C.mesh_object("hexnut", bm, materials=[nut_m])
    bev = hexo.modifiers.new("bevel", 'BEVEL')
    bev.width = 0.35
    bev.segments = 3
    C.shade_smooth(hexo, 40)
    C.lathe("bushing", C.rounded_profile([(0, 2.9), (nd * 0.62, 2.9), (nd * 0.62, 4.6), (0, 4.6)], [0, 0, 0.3, 0]),
            segments=64, materials=[nut_m])

    pivot = bpy.data.objects.new("batpivot", None)
    C.link(pivot)
    pivot.location.z = 4.0
    lever = C.lathe("lever", C.rounded_profile(
        [(0, 0), (float(bat.get('thickness', 1.25)), 0), (float(bat.get('thickness', 1.25)) * 0.75, L - 1.6), (0, L - 1.6)], [0, 0, 0.2, 0]), segments=48, materials=[chrome])
    lever.parent = pivot
    bm = bmesh.new()
    bmesh.ops.create_uvsphere(bm, u_segments=32, v_segments=16, radius=float(bat.get('thickness', 1.25)) * 1.45)
    ball = C.mesh_object("ball", bm, smooth_angle=80, materials=[chrome])
    ball.location.z = L - 1.4
    ball.parent = pivot

    files = []
    for state in ("off", "on"):
        tilt = ang if state == "off" else -ang        # rotate about X: + tips the lever towards -Y (down)
        pivot.rotation_euler = (tilt, 0.0, 0.0)
        path = os.path.join(job['tmp'], "%s.png" % state)
        C.render_to(path)
        files.append(path)
    return {"frameWidth": W, "frameHeight": Hpx, "anchor": anchor, "frames": files, "size": [tw, th]}
