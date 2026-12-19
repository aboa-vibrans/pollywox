"""Panel backgrounds (one per page) and display glass overlays.

A panel is rendered in two passes:
  1. an "ink mask": every printed element (labels, titles, knob scales, fader
     scales, frames, logo) drawn flat in emission colours, R = ink, G = accent
     ink, B = paint, at twice the panel resolution;
  2. the photoreal panel: a metal / powder-coated slab with fader slots and
     display windows cut into it, screws, display bezels and LCD glass. Its
     material prints the mask onto the surface as real ink, with a hint of
     relief, so text gets the same light as everything else.
"""

import math
import os

import bpy
import bmesh

from . import common as C
from . import materials as M


# ---------------------------------------------------------------------------
# ink mask primitives (coordinates in UI pixels, converted here)
# ---------------------------------------------------------------------------

class Mask:
    def __init__(self, job):
        self.job = job
        self.ppm = job['ppm']
        self.fonts = {}
        self.mats = {
            'ink': C.hex_to_rgb('#ff0000', linear=False),
            'accent': (0.0, 1.0, 0.0),
            'paint': (0.0, 0.0, 1.0),
            'knockout': (0.0, 0.0, 0.0),
        }
        self.materials = {k: M.emission("mask_" + k, v, 1.0) for k, v in self.mats.items()}
        self.z = 0.0

    def mm(self, x, y):
        return (x / self.ppm, -y / self.ppm)

    def _next_z(self):
        self.z += 0.01
        return self.z

    def font(self, key):
        path = self.job['fonts'].get(key) or self.job['fonts'].get('label')
        if path not in self.fonts:
            self.fonts[path] = bpy.data.fonts.load(path)
        return self.fonts[path]

    def text(self, s, x, y, size, font='label', ink='ink', align='center', tracking=0.0, z=None):
        cu = bpy.data.curves.new("txt", 'FONT')
        cu.body = s
        cu.font = self.font(font)
        cu.size = size / self.ppm
        cu.align_x = {'center': 'CENTER', 'left': 'LEFT', 'right': 'RIGHT'}[align]
        cu.align_y = 'CENTER'
        cu.space_character = 1.0 + float(tracking)
        ob = bpy.data.objects.new("txt", cu)
        X, Y = self.mm(x, y)
        ob.location = (X, Y, z if z is not None else self._next_z() + 1.0)
        ob.data.materials.append(self.materials[ink])
        C.link(ob)
        return ob

    def quad(self, pts_px, ink='ink', z=None):
        bm = bmesh.new()
        vs = [bm.verts.new((*self.mm(px, py), 0.0)) for (px, py) in pts_px]
        bm.faces.new(vs)
        ob = C.mesh_object("q", bm, materials=[self.materials[ink]])
        ob.location.z = z if z is not None else self._next_z()
        return ob

    def rect(self, x, y, w, h, ink='ink', z=None):
        return self.quad([(x, y + h), (x + w, y + h), (x + w, y), (x, y)], ink, z)

    def stroke(self, pts, width, ink='ink', closed=False, z=None):
        """Thick polyline made of overlapping quads with round-ish joints."""
        bm = bmesh.new()
        n = len(pts)
        segs = n if closed else n - 1
        hw = width / 2.0
        for i in range(segs):
            (x0, y0), (x1, y1) = pts[i], pts[(i + 1) % n]
            dx, dy = x1 - x0, y1 - y0
            L = math.hypot(dx, dy)
            if L < 1e-6:
                continue
            ux, uy = dx / L, dy / L
            nx, ny = -uy * hw, ux * hw
            ex, ey = ux * hw * 0.5, uy * hw * 0.5       # slight overlap at the joints
            quad = [(x0 - ex + nx, y0 - ey + ny), (x1 + ex + nx, y1 + ey + ny),
                    (x1 + ex - nx, y1 + ey - ny), (x0 - ex - nx, y0 - ey - ny)]
            vs = [bm.verts.new((*self.mm(px, py), 0.0)) for (px, py) in quad]
            try:
                bm.faces.new(vs)
            except ValueError:
                pass
        ob = C.mesh_object("s", bm, materials=[self.materials[ink]])
        ob.location.z = z if z is not None else self._next_z()
        return ob

    def radial_tick(self, cx, cy, ang_deg, r0, r1, width, ink='ink'):
        a = math.radians(ang_deg)
        dx, dy = -math.sin(a), -math.cos(a)        # pointer convention, y down in pixels
        self.stroke([(cx + dx * r0, cy + dy * r0), (cx + dx * r1, cy + dy * r1)], width, ink)

    def dot(self, cx, cy, r, ink='ink'):
        pts = [(cx + r * math.cos(2 * math.pi * i / 24), cy + r * math.sin(2 * math.pi * i / 24)) for i in range(24)]
        return self.quad(list(reversed(pts)), ink)


# Small printed icons (waveforms, envelope shapes). Coordinates are in units of the icon
# half-width; y points up. A label string "@name" prints the icon instead of text.
ICONS = {
    'tri':    [[(-1, -0.5), (-0.5, 0.5), (0, -0.5), (0.5, 0.5), (1, -0.5)]],
    'saw':    [[(-1, -0.5), (0, 0.5), (0, -0.5), (1, 0.5), (1, -0.5)]],
    'square': [[(-1, -0.5), (-1, 0.5), (-0.5, 0.5), (-0.5, -0.5), (0, -0.5), (0, 0.5), (0.5, 0.5), (0.5, -0.5), (1, -0.5)]],
    'pulse':  [[(-1, -0.5), (-1, 0.5), (-0.75, 0.5), (-0.75, -0.5), (0, -0.5), (0, 0.5), (0.25, 0.5), (0.25, -0.5), (1, -0.5)]],
    'narrow': [[(-1, -0.5), (-1, 0.5), (-0.88, 0.5), (-0.88, -0.5), (0, -0.5), (0, 0.5), (0.12, 0.5), (0.12, -0.5), (1, -0.5)]],
    'random': [[(-1, 0.1), (-0.6, 0.1), (-0.6, -0.5), (-0.2, -0.5), (-0.2, 0.5), (0.2, 0.5), (0.2, -0.2), (0.6, -0.2), (0.6, 0.3), (1, 0.3)]],
    'noise':  [[(-1, 0.0), (-0.85, 0.45), (-0.7, -0.3), (-0.55, 0.2), (-0.4, -0.5), (-0.25, 0.35), (-0.1, -0.1), (0.05, 0.5),
                (0.2, -0.4), (0.35, 0.15), (0.5, -0.25), (0.65, 0.45), (0.8, -0.45), (1, 0.1)]],
    'trap':   [[(-1, -0.5), (-0.6, 0.5), (-0.25, 0.05), (0.45, 0.05), (1, -0.5)]],
    'ad':     [[(-1, -0.5), (-0.45, 0.5), (1, -0.5)]],
}


def print_label(mk, text, x, y, size, font='label', ink='ink', align='center', tracking=0.0):
    """Text, or an icon when the string is '@name' (icon width ~ 1.9 x the text size)."""
    if text and text.startswith('@') and text[1:] in ICONS:
        hw = size * 0.95
        if align == 'left':
            x += hw
        elif align == 'right':
            x -= hw
        for line in ICONS[text[1:]]:
            mk.stroke([(x + px * hw, y - py * hw * 0.9) for (px, py) in line], max(1.6, size * 0.11), ink)
        return
    mk.text(text, x, y, size, font, ink, align, tracking)


def rounded_rect_px(x, y, w, h, r, steps=8):
    pts = C.rounded_rect_points(w, h, r, steps)
    return [(x + w / 2.0 + px, y + h / 2.0 - py) for (px, py) in pts]


# ---------------------------------------------------------------------------
# what gets printed for each widget
# ---------------------------------------------------------------------------

def _label_size(job):
    return float(job['page'].get('labelSize', 20)) * float(job.get('textScale', 1.0))


def print_widget(mk, w, style, job):
    kind = w['type']
    ls = float(w['labelSize']) * float(job.get('textScale', 1.0)) if 'labelSize' in w else _label_size(job)
    x, y = float(w.get('x', 0)), float(w.get('y', 0))
    label = w.get('label')
    if kind == 'knob':
        D = float(style['diameter'])
        sc = style.get('scale')
        R = D / 2.0
        sweep = float(style.get('sweep', 300.0))
        positions = w.get('positions')
        if positions:
            # rotary selector: a tick and a label (or icon) at every detent
            n = len(positions)
            r0 = R * float((sc or {}).get('radius', 1.12))
            ln = R * float((sc or {}).get('length', 0.12))
            tw = float((sc or {}).get('width', 2.2))
            psize = ls * float(w.get('positionSize', 0.85))
            for i, lab in enumerate(positions):
                v = i / (n - 1) if n > 1 else 0.0
                ang = sweep / 2.0 - sweep * v
                mk.radial_tick(x, y, ang, r0, r0 + ln, tw)
                a = math.radians(ang)
                rn = r0 + ln + psize * (1.1 if lab.startswith('@') else 0.75) + float(w.get('positionGap', 0))
                print_label(mk, lab, x - math.sin(a) * rn, y - math.cos(a) * rn, psize, 'small')
            sc = None
            if label:
                mk.text(label, x, y + R + ls * 1.05, ls, 'label', tracking=0.08)
            label = None
        if sc:
            n = int(sc.get('ticks', 11))
            major = int(sc.get('major', 5)) or 1
            r0 = R * float(sc.get('radius', 1.1))
            ln = R * float(sc.get('length', 0.08))
            tw = float(sc.get('width', 2.0))
            bip = bool(sc.get('bipolar'))
            for i in range(n):
                v = i / (n - 1)
                ang = sweep / 2.0 - sweep * v
                is_major = (i % major == 0) or i == n - 1
                centre = bip and abs(v - 0.5) < 1e-6
                r1 = r0 + ln * (1.7 if is_major else 1.0)
                mk.radial_tick(x, y, ang, r0, r1, tw * (1.35 if is_major else 1.0), 'accent' if centre else 'ink')
                if sc.get('numbers') and is_major:
                    rn = r1 + ls * 0.7
                    a = math.radians(ang)
                    label_v = int(round(v * 10))
                    mk.text(str(label_v), x - math.sin(a) * rn, y - math.cos(a) * rn, ls * 0.8, 'small')
            if bip:
                for (v, sym) in ((0.0, "\u2013"), (1.0, "+")):
                    # beside the end ticks, outward, so they clear a wide label below the knob
                    ang = math.radians((sweep / 2.0 - 22.0) * (1 if v == 0.0 else -1))
                    rn = r0 + ln * 1.7 + ls * 1.0
                    mk.text(sym, x - math.sin(ang) * rn, y - math.cos(ang) * rn, ls * 1.1, 'title')
        if label:
            low = R
            if sc:
                r1max = R * float(sc.get('radius', 1.1)) + R * float(sc.get('length', 0.08)) * 1.7
                low = max(R, 0.87 * r1max)
                if sc.get('numbers'):
                    rn = r1max + ls * 0.7
                    low = max(low, 0.87 * rn + ls * 0.45)
            mk.text(label, x, y + low + ls * 0.8, ls, 'label', tracking=0.08)
    elif kind == 'fader':
        cap = style.get('cap') or {}
        travel = float(style.get('travel', 250))
        cl = float(cap.get('length', 70))
        sc = style.get('scale')
        if sc:
            n = int(sc.get('ticks', 11))
            major = int(sc.get('major', 5)) or 1
            off = float(sc.get('offset', 30))
            ln = float(sc.get('length', 8))
            tw = float(sc.get('width', 2.0))
            sides = {'left': [-1], 'right': [1], 'both': [-1, 1]}[sc.get('side', 'left')]
            for i in range(n):
                v = i / (n - 1)
                ty = y + travel / 2.0 - v * travel
                is_major = (i % major == 0) or i == n - 1
                L = ln * (1.6 if is_major else 1.0)
                for sd in sides:
                    x0 = x + sd * off
                    x1 = x0 + sd * L
                    mk.stroke([(x0, ty), (x1, ty)], tw * (1.3 if is_major else 1.0))
        if label:
            mk.text(label, x, y + travel / 2.0 + cl / 2.0 + ls * 1.1, ls, 'label', tracking=0.08)
    elif kind in ('button', 'radio'):
        n = len(w.get('labels', [])) if kind == 'radio' else 1
        bw = float(style.get('width', 56))
        bh = float(style.get('height', 40))
        led = style.get('led') or {}
        foot_h = bh + ((float(led.get('gap', 8)) + float(led.get('size', 8))) if led.get('position') == 'top' else 0)
        dx = float(w.get('dx', bw + 8))
        labels = w.get('labels') if kind == 'radio' else [label]
        for i in range(n):
            bx = x + i * dx
            lab = labels[i] if i < len(labels) else None
            if not lab:
                continue
            pos = w.get('labelPos', 'below')
            if pos == 'right':
                mk.text(lab, bx + bw / 2.0 + 12, y + (foot_h - bh) / 2.0, ls, 'label', align='left', tracking=0.08)
            elif pos == 'above':
                mk.text(lab, bx, y - foot_h / 2.0 - ls * 0.9, ls, 'label', tracking=0.08)
            else:
                mk.text(lab, bx, y + foot_h / 2.0 + ls * 0.85, ls * (0.9 if kind == 'radio' else 1.0), 'label', tracking=0.06)
        title = w.get('title')
        if title:
            cx = x + (n - 1) * dx / 2.0
            ty = y - foot_h / 2.0 - ls * 1.1
            mk.text(title, cx, ty, ls, 'label', ink='accent', tracking=0.12)
            # thin rules either side of the title, spanning the group
            half = (n - 1) * dx / 2.0 + bw / 2.0
            tw = len(title) * ls * 0.62 / 2.0 + 10
            if half - tw > 6:
                mk.stroke([(cx - half, ty), (cx - tw, ty)], 1.5)
                mk.stroke([(cx + tw, ty), (cx + half, ty)], 1.5)
    elif kind == 'toggle':
        th = float(style.get('height', 76))
        if label:
            print_label(mk, label, x, y - th / 2.0 - ls * 0.6, ls, 'label', tracking=0.08)
        if w.get('labelOff'):
            print_label(mk, w['labelOff'], x, y + th / 2.0 + ls * 0.9 + 12, ls, 'label', tracking=0.08)
        if w.get('title'):
            mk.text(w['title'], x, y - th / 2.0 - ls * 2.0, ls * 0.8, 'small', ink='accent', tracking=0.08)


def build_mask(job, path):
    C.reset_scene()
    Wpx, Hpx = job['canvas']
    ppm = job['ppm']
    C.setup_render(job['render'], Wpx * 2, Hpx * 2, 16, transparent=False, standard_view=True)
    C.add_camera(Wpx / 2.0 / ppm, -Hpx / 2.0 / ppm, Wpx * 2, Hpx * 2, ppm * 2)
    C.add_lighting(job['lighting'], black_world=True)
    mk = Mask(job)
    page = job['page']
    ls = _label_size(job)
    for p in page.get('prints', []):
        mk.text(p['text'], p['x'], p['y'], float(p['size']) * float(job.get('textScale', 1.0)) if 'size' in p else ls, p.get('font', 'label'), p.get('ink', 'ink'),
                p.get('align', 'center'), p.get('tracking', 0.0))
    for sec in page.get('sections', []):
        x, y, w, h = sec['rect']
        pts = rounded_rect_px(x, y, w, h, float(sec.get('radius', 10)))
        mk.stroke(pts, float(sec.get('line', 1.6)), closed=True, z=0.005)
        t = sec.get('title')
        if t:
            tsz = float(sec.get('titleSize', page.get('titleSize', 20))) * float(job.get('textScale', 1.0))
            tx = x + 22
            # knockout behind the title, then the title itself
            tw = len(t) * tsz * 0.72 + 16
            mk.rect(tx - 8, y - tsz * 0.7, tw, tsz * 1.4, 'knockout', z=0.5)
            mk.text(t, tx, y, tsz, 'title', 'accent', 'left', 0.14, z=1.5)
    for w in page.get('widgets', []):
        st = job['styles'].get(w.get('style'))
        if st is not None:
            print_widget(mk, w, st, job)
    C.render_to(path)


# ---------------------------------------------------------------------------
# the photoreal panel
# ---------------------------------------------------------------------------

def _panel_material(job, mask_path, W_mm, H_mm):
    ps = job['panelStyle']
    m, nb = M.new_material("panel")
    co = nb.obj_coords()
    mapping = nb.node('ShaderNodeMapping')
    mapping.inputs['Scale'].default_value = (1.0 / W_mm, 1.0 / H_mm, 1.0)
    mapping.inputs['Location'].default_value = (0.0, 1.0, 0.0)
    nb.set(mapping.inputs['Vector'], co)
    tex = nb.node('ShaderNodeTexImage')
    tex.image = bpy.data.images.load(mask_path)
    tex.image.colorspace_settings.name = 'Non-Color'
    tex.interpolation = 'Cubic'
    tex.extension = 'EXTEND'
    nb.links.new(mapping.outputs[0], tex.inputs['Vector'])
    sep = nb.node('ShaderNodeSeparateColor')
    nb.links.new(tex.outputs['Color'], sep.inputs[0])
    r, g, b = sep.outputs[0], sep.outputs[1], sep.outputs[2]

    relief = nb.math('ADD', nb.math('MAXIMUM', r, g), nb.math('MULTIPLY', b, 0.5))
    base_spec = ps.get('material') or {"preset": "anodized"}
    normal = M.micro_bump(nb, base_spec, tangent='x')
    bump = nb.node('ShaderNodeBump')
    bump.inputs['Strength'].default_value = 0.35
    bump.inputs['Distance'].default_value = 0.015
    nb.set(bump.inputs['Height'], relief)
    if normal is not None:
        nb.links.new(normal, bump.inputs['Normal'])
    n_out = bump.outputs['Normal']

    shader = M.principled(nb, base_spec, tangent='x', normal=normal)
    paint = M.principled(nb, dict({"preset": "ink"}, **(ps.get('paint') or {"color": "#111111"})), normal=n_out)
    ink = M.principled(nb, dict({"preset": "ink"}, **(ps.get('ink') or {"color": "#eeeeee"})), normal=n_out)
    acc = M.principled(nb, dict({"preset": "ink"}, **(ps.get('accent') or {"color": "#ff8800"})), normal=n_out)
    shader = nb.mix_shader(b, shader, paint)
    shader = nb.mix_shader(r, shader, ink)
    shader = nb.mix_shader(g, shader, acc)
    nb.output(shader)
    return m


def _screw(x_mm, y_mm, d_mm, spec, rot):
    r = d_mm / 2.0
    m, nb = M.new_material("screw")
    co = nb.obj_coords()
    x, y, _ = nb.xyz(co)
    # Phillips cross: two slots
    w = r * 0.16
    l = r * 0.62
    ax, ay = nb.math('ABSOLUTE', x), nb.math('ABSOLUTE', y)
    s1 = nb.math('MULTIPLY', nb.math('LESS_THAN', ax, w), nb.math('LESS_THAN', ay, l))
    s2 = nb.math('MULTIPLY', nb.math('LESS_THAN', ay, w), nb.math('LESS_THAN', ax, l))
    cross = nb.math('MAXIMUM', s1, s2)
    bump = nb.node('ShaderNodeBump')
    bump.inputs['Strength'].default_value = 1.0
    bump.inputs['Distance'].default_value = 0.4
    bump.invert = True
    nb.set(bump.inputs['Height'], cross)
    metal = M.principled(nb, spec, normal=bump.outputs['Normal'])
    dark = M.principled(nb, {"preset": "steel", "color": "#202022", "roughness": 0.5}, normal=bump.outputs['Normal'])
    nb.output(nb.mix_shader(nb.math('MULTIPLY', cross, 0.8), metal, dark))
    prof = [(0, 0.95)] + [(r * (i / 8.0), 0.95 * (1 - (i / 8.0) ** 2.2)) for i in range(1, 9)] + [(r, 0.0)]
    ob = C.lathe("screw", prof, segments=48, materials=[m], smooth_angle=60)
    ob.location = (x_mm, y_mm, 0.0)
    ob.rotation_euler.z = rot
    # countersink shadow ring
    ring = C.lathe("screwring", [(r * 0.98, -0.02), (r * 1.18, -0.02), (r * 1.18, 0.0), (r * 0.98, 0.0)], segments=48,
                   materials=[M.simple("ringmat", {"preset": "plastic", "color": "#0a0a0a", "roughness": 0.8})])
    ring.location = (x_mm, y_mm, 0.001)
    return ob


def _lcd_material(name, ds, w_mm, h_mm, ppm):
    sc = ds.get('screen') or {}
    m, nb = M.new_material(name)
    co = nb.obj_coords()
    x, y, _ = nb.xyz(co)
    # vignette: 1 in the middle, falling off to the edges
    ux = nb.math('ABSOLUTE', nb.math('DIVIDE', x, w_mm / 2.0))
    uy = nb.math('ABSOLUTE', nb.math('DIVIDE', y, h_mm / 2.0))
    edge = nb.math('MAXIMUM', nb.math('POWER', ux, 6.0), nb.math('POWER', uy, 4.0))
    vig = nb.math('SUBTRACT', 1.0, nb.math('MULTIPLY', edge, float(sc.get('vignette', 0.5))))
    # faint pixel grid
    grid = float(sc.get('grid', 0)) / ppm
    lum = vig
    if grid > 0:
        gx = nb.math('ABSOLUTE', nb.math('SINE', nb.math('MULTIPLY', x, math.pi / grid)))
        gy = nb.math('ABSOLUTE', nb.math('SINE', nb.math('MULTIPLY', y, math.pi / grid)))
        g = nb.math('MULTIPLY', nb.smoothstep(0.0, 0.35, gx), nb.smoothstep(0.0, 0.35, gy))
        lum = nb.math('MULTIPLY', vig, nb.math('ADD', 0.88, nb.math('MULTIPLY', g, 0.12)))
    glow = C.hex_to_rgb(sc.get('glow', '#ff8800'))
    gs = float(sc.get('glowStrength', 0.1))
    em = nb.node('ShaderNodeEmission')
    nb.set(em.inputs['Color'], glow)
    nb.set(em.inputs['Strength'], nb.math('MULTIPLY', lum, gs))
    diff = M.principled(nb, {"preset": "plastic", "color": sc.get('color', '#101010'), "roughness": 0.55, "specular": 0.2})
    add = nb.node('ShaderNodeAddShader')
    nb.links.new(diff, add.inputs[0])
    nb.links.new(em.outputs[0], add.inputs[1])
    nb.output(add.outputs[0])
    return m


def build_panel(job, mask_path, out_path):
    C.reset_scene()
    Wpx, Hpx = job['canvas']
    ppm = job['ppm']
    W, H = Wpx / ppm, Hpx / ppm
    ps = job['panelStyle']
    C.setup_render(job['render'], Wpx, Hpx, job['samples'], transparent=False)
    C.add_camera(W / 2.0, -H / 2.0, Wpx, Hpx, ppm)
    C.add_lighting(job['lighting'])

    thick = float(ps.get('thickness', 2.0))
    pmat = _panel_material(job, mask_path, W, H)
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1.0)
    for v in bm.verts:
        v.co.x = (v.co.x + 0.5) * W
        v.co.y = (v.co.y - 0.5) * H
        v.co.z = (v.co.z - 0.5) * thick
    panel = C.mesh_object("panel", bm, materials=[pmat])

    cutters = []
    page = job['page']
    dark = M.simple("slotfloor", {"preset": "rubber", "color": "#060606", "roughness": 0.85})
    slot_depth = float(ps.get('slotDepth', 4.0))
    for w in page.get('widgets', []):
        st = job['styles'].get(w.get('style'))
        if not st:
            continue
        X, Y = float(w.get('x', 0)) / ppm, -float(w.get('y', 0)) / ppm
        if w['type'] == 'fader':
            slot = st.get('slot') or {}
            sw = float(slot.get('width', 10)) / ppm
            sl = (float(st.get('travel', 250)) + 2 * float(slot.get('extra', 8))) / ppm
            vertical = st.get('orientation', 'vertical') == 'vertical'
            cw, ch_ = (sw, sl) if vertical else (sl, sw)
            cut = C.rounded_box("cut", cw, ch_, 20.0, min(cw, ch_) / 2.0, z0=-10.0)
            cut.location = (X, Y, 0)
            cutters.append(cut)
            floor = C.rounded_box("slotfloor", cw + 2, ch_ + 2, 0.2, 1.0, z0=-slot_depth, materials=[dark])
            floor.location = (X, Y, 0)
        elif w['type'] == 'display':
            x, y, ww, hh = w['rect']
            bz = st.get('bezel') or {}
            bw = float(bz.get('width', 10)) / ppm
            cx, cy = (x + ww / 2.0) / ppm, -(y + hh / 2.0) / ppm
            sw, sh = ww / ppm, hh / ppm
            recess = float(st.get('recess', 1.2))
            cut = C.rounded_box("cut", sw + bw, sh + bw, 20.0, 1.0, z0=-10.0)
            cut.location = (cx, cy, 0)
            cutters.append(cut)
            # bezel frame: outer rounded box minus the screen opening
            bez_mat = M.simple("bezel", bz.get('material') or {"preset": "plastic", "color": "#0c0c0c"})
            outer = C.rounded_box("bezel", sw + 2 * bw, sh + 2 * bw, recess + float(bz.get('height', 1.0)),
                                  float(bz.get('radius', 10)) / ppm, z0=-recess - 0.5, materials=[bez_mat])
            outer.location = (cx, cy, 0)
            inner = C.rounded_box("bezelcut", sw, sh, 40.0, 0.8, z0=-20.0)
            inner.location = (cx, cy, 0)
            boo = outer.modifiers.new("hole", 'BOOLEAN')
            boo.operation = 'DIFFERENCE'
            boo.solver = 'EXACT'
            boo.object = inner
            bev = outer.modifiers.new("bevel", 'BEVEL')
            bev.width = 0.5
            bev.segments = 4
            bev.limit_method = 'ANGLE'
            bev.angle_limit = math.radians(40)
            inner.hide_render = True
            # the LCD itself
            lcd = C.rounded_box("lcd", sw + 0.4, sh + 0.4, 0.3, 0.6, z0=-recess - 0.3,
                                materials=[_lcd_material("lcd", st, sw, sh, ppm)])
            lcd.location = (cx, cy, 0)

    for i, cut in enumerate(cutters):
        cut.hide_render = True
        cut.display_type = 'WIRE'
        mod = panel.modifiers.new("cut%d" % i, 'BOOLEAN')
        mod.operation = 'DIFFERENCE'
        mod.solver = 'EXACT'
        mod.object = cut
    bev = panel.modifiers.new("bevel", 'BEVEL')
    bev.width = float(ps.get('edgeBevel', 0.35))
    bev.segments = 3
    bev.limit_method = 'ANGLE'
    bev.angle_limit = math.radians(45)

    scr = ps.get('screws')
    if scr:
        inset = float(scr.get('inset', 16))
        d = float(scr.get('diameter', 13)) / ppm
        pts = page.get('screws') or [[inset, inset], [Wpx - inset, inset], [inset, Hpx - inset], [Wpx - inset, Hpx - inset]]
        for k, (sx, sy) in enumerate(pts):
            _screw(sx / ppm, -sy / ppm, d, scr.get('material') or {"preset": "steel"}, rot=0.4 + 1.3 * k)

    C.render_to(out_path)


# ---------------------------------------------------------------------------
# display glass overlay (transparent PNG with reflections only)
# ---------------------------------------------------------------------------

def build_glass(job, out_path):
    C.reset_scene()
    ds = job['style']
    ppm = job['ppm']
    wpx, hpx = job['size']
    w, h = wpx / ppm, hpx / ppm
    gl = ds.get('glass') or {}
    C.setup_render(job['render'], wpx, hpx, job['samples'], transparent=True)
    s = bpy.context.scene
    s.cycles.film_transparent_glass = True
    C.add_camera(0.0, 0.0, wpx, hpx, ppm)
    C.add_lighting(job['lighting'])
    m, nb = M.new_material("glass")
    g = nb.node('ShaderNodeBsdfGlass')
    g.inputs['Roughness'].default_value = float(gl.get('roughness', 0.02))
    g.inputs['IOR'].default_value = 1.5
    nb.output(g.outputs[0])
    C.rounded_box("glass", w + 1, h + 1, 0.6, 0.5, z0=0.0, materials=[m])
    # A soft diagonal "window" reflection: an emissive card above the glass, invisible to the camera.
    sheen = float(gl.get('sheen', 0.3))
    if sheen > 0:
        cm, nb = M.new_material("card")
        co = nb.obj_coords()
        x, y, _ = nb.xyz(co)
        diag = nb.math('ADD', nb.math('MULTIPLY', x, 0.55), y)
        band = nb.math('SUBTRACT', 1.0, nb.smoothstep(0.0, h * 0.9, nb.math('ABSOLUTE', nb.math('SUBTRACT', diag, h * 0.25))))
        e = nb.node('ShaderNodeEmission')
        e.inputs['Color'].default_value = (1, 1, 1, 1)
        nb.set(e.inputs['Strength'], nb.math('MULTIPLY', nb.math('POWER', band, 1.6), sheen * 2.0))
        nb.output(e.outputs[0])
        bm = bmesh.new()
        bmesh.ops.create_grid(bm, x_segments=1, y_segments=1, size=max(w, h) * 1.5)
        card = C.mesh_object("card", bm, materials=[cm])
        card.location.z = 30.0
        card.rotation_euler.x = math.pi    # face down
        card.visible_camera = False
        card.visible_shadow = False
    C.render_to(out_path)
