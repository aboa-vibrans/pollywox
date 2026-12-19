"""Shared scene setup for every Pollywox asset render.

Units: 1 Blender unit = 1 mm. UI pixels convert with render.pxPerMm.
Every asset is shot with a top-down orthographic camera and the same
sun + HDRI rig, so separately rendered widgets composite onto separately
rendered panels with matching light, shadows and reflections.
"""

import math
import os

import bpy
import bmesh
from mathutils import Vector

BLENDER_4_1 = bpy.app.version >= (4, 1, 0)

_gpu_checked = None


def reset_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    s = bpy.context.scene
    s.unit_settings.system = 'METRIC'
    s.unit_settings.scale_length = 0.001
    return s


def enable_gpu():
    """Use CUDA if present (OptiX hangs on this machine's Blender build); otherwise CPU.

    read_factory_settings() resets the preferences, so the device is re-applied on every call.
    """
    global _gpu_checked
    prefs = bpy.context.preferences.addons['cycles'].preferences
    kinds = (_gpu_checked,) if _gpu_checked else ('CUDA', 'HIP', 'METAL', 'ONEAPI')
    if _gpu_checked is False:
        return False
    for kind in kinds:
        try:
            prefs.compute_device_type = kind
            prefs.get_devices()
        except Exception:
            continue
        devs = [d for d in prefs.devices if d.type == kind]
        if devs:
            for d in prefs.devices:
                d.use = d.type == kind
            if _gpu_checked is None:
                print("[art] rendering on %s: %s" % (kind, ", ".join(d.name for d in devs)), flush=True)
            _gpu_checked = kind
            return True
    print("[art] no GPU found, rendering on CPU", flush=True)
    _gpu_checked = False
    return False


def setup_render(cfg, width, height, samples, transparent=True, standard_view=False):
    s = bpy.context.scene
    s.render.engine = 'CYCLES'
    gpu = enable_gpu()
    s.cycles.device = 'GPU' if gpu else 'CPU'
    s.cycles.samples = int(samples)
    s.cycles.use_adaptive_sampling = True
    s.cycles.adaptive_threshold = 0.004
    s.cycles.use_denoising = False
    s.cycles.max_bounces = 8
    s.cycles.glossy_bounces = 6
    s.cycles.transmission_bounces = 8
    s.cycles.transparent_max_bounces = 8
    s.cycles.caustics_reflective = False
    s.cycles.caustics_refractive = False
    s.cycles.blur_glossy = 0.5
    s.cycles.sample_clamp_indirect = 3.0
    s.cycles.pixel_filter_type = 'BLACKMAN_HARRIS'
    s.cycles.filter_width = 1.5
    s.render.use_persistent_data = True
    s.render.resolution_x = int(width)
    s.render.resolution_y = int(height)
    s.render.resolution_percentage = 100
    s.render.film_transparent = transparent
    s.cycles.film_transparent_glass = False
    s.render.image_settings.file_format = 'PNG'
    s.render.image_settings.color_mode = 'RGBA'
    s.render.image_settings.color_depth = '8'
    s.render.image_settings.compression = 15
    s.render.dither_intensity = 1.0
    if standard_view:
        s.view_settings.view_transform = 'Standard'
        s.view_settings.look = 'None'
        s.view_settings.exposure = 0.0
    else:
        s.view_settings.view_transform = cfg.get('view', 'AgX')
        try:
            s.view_settings.look = cfg.get('look', 'None')
        except TypeError:
            s.view_settings.look = 'None'
        s.view_settings.exposure = float(cfg.get('exposure', 0.0))
    s.view_settings.gamma = 1.0
    return s


def add_camera(cx_mm, cy_mm, width_px, height_px, ppm):
    """Top-down orthographic camera centred on (cx, cy) showing width x height pixels."""
    cam_data = bpy.data.cameras.new("cam")
    cam_data.type = 'ORTHO'
    w_mm, h_mm = width_px / ppm, height_px / ppm
    if w_mm >= h_mm:
        cam_data.sensor_fit = 'HORIZONTAL'
        cam_data.ortho_scale = w_mm
    else:
        cam_data.sensor_fit = 'VERTICAL'
        cam_data.ortho_scale = h_mm
    cam_data.clip_start = 1.0
    cam_data.clip_end = 2000.0
    cam = bpy.data.objects.new("cam", cam_data)
    cam.location = (cx_mm, cy_mm, 500.0)
    cam.rotation_euler = (0.0, 0.0, 0.0)
    bpy.context.scene.collection.objects.link(cam)
    bpy.context.scene.camera = cam
    return cam


def hdri_path(name):
    for base in (bpy.utils.system_resource('DATAFILES'), "/usr/share/blender/datafiles"):
        if not base:
            continue
        p = os.path.join(base, "studiolights", "world", name)
        if os.path.isfile(p):
            return p
    return None


def add_lighting(light_cfg, black_world=False):
    s = bpy.context.scene
    world = bpy.data.worlds.new("world")
    s.world = world
    world.use_nodes = True
    nt = world.node_tree
    nt.nodes.clear()
    out = nt.nodes.new('ShaderNodeOutputWorld')
    bg = nt.nodes.new('ShaderNodeBackground')
    nt.links.new(bg.outputs[0], out.inputs[0])
    if black_world:
        bg.inputs['Color'].default_value = (0, 0, 0, 1)
        bg.inputs['Strength'].default_value = 0.0
        return
    path = hdri_path(light_cfg.get('hdri', 'studio.exr'))
    if path:
        env = nt.nodes.new('ShaderNodeTexEnvironment')
        env.image = bpy.data.images.load(path, check_existing=True)
        mapping = nt.nodes.new('ShaderNodeMapping')
        coord = nt.nodes.new('ShaderNodeTexCoord')
        mapping.inputs['Rotation'].default_value = (0, 0, math.radians(light_cfg.get('hdriRotation', 0)))
        nt.links.new(coord.outputs['Generated'], mapping.inputs['Vector'])
        nt.links.new(mapping.outputs[0], env.inputs['Vector'])
        nt.links.new(env.outputs['Color'], bg.inputs['Color'])
    else:
        bg.inputs['Color'].default_value = (0.5, 0.5, 0.52, 1)
    bg.inputs['Strength'].default_value = float(light_cfg.get('hdriStrength', 0.5))

    sun_data = bpy.data.lights.new("sun", 'SUN')
    sun_data.energy = float(light_cfg.get('sunStrength', 3.0))
    sun_data.angle = math.radians(float(light_cfg.get('sunAngle', 8.0)))
    sun = bpy.data.objects.new("sun", sun_data)
    az = math.radians(float(light_cfg.get('sunAzimuth', 135)))   # 135 = light from the upper left
    el = math.radians(float(light_cfg.get('sunElevation', 50)))
    # Direction the light travels (from the sun towards the panel).
    to_dir = Vector((-math.cos(az) * math.cos(el), -math.sin(az) * math.cos(el), -math.sin(el)))
    sun.rotation_euler = to_dir.to_track_quat('-Z', 'Y').to_euler()
    s.collection.objects.link(sun)

    # A huge, uniform overhead softbox: flat metal seen straight from above mirrors it
    # identically everywhere, so it brightens tops without breaking consistency between
    # separately rendered widgets and panels.
    soft = float(light_cfg.get('softboxStrength', 0.0))
    if soft > 0:
        size = float(light_cfg.get('softboxSize', 4000.0))
        a_data = bpy.data.lights.new("softbox", 'AREA')
        a_data.shape = 'SQUARE'
        a_data.size = size
        a_data.energy = soft * size * size / 1000.0
        a_data.cycles.is_portal = False
        # No shadows from the softbox: they would spread a faint, frame-wide darkening
        # into the widgets' shadow catchers. The sun provides the cast shadows.
        try:
            a_data.cycles.cast_shadow = False
        except AttributeError:
            pass
        try:
            a_data.use_shadow = False
        except AttributeError:
            pass
        a = bpy.data.objects.new("softbox", a_data)
        a.location = (0.0, 0.0, float(light_cfg.get('softboxHeight', 900.0)))
        s.collection.objects.link(a)

    fill = float(light_cfg.get('fillStrength', 0.0))
    if fill > 0:
        f_data = bpy.data.lights.new("fill", 'SUN')
        f_data.energy = fill
        f_data.angle = math.radians(40)
        f = bpy.data.objects.new("fill", f_data)
        f.rotation_euler = Vector((0.4, 0.4, -1)).to_track_quat('-Z', 'Y').to_euler()
        s.collection.objects.link(f)


def shadow_length_mm(height_mm, light_cfg):
    el = math.radians(float(light_cfg.get('sunElevation', 50)))
    return height_mm / max(0.15, math.tan(el))


def link(obj):
    bpy.context.scene.collection.objects.link(obj)
    return obj


def mesh_object(name, bm, smooth_angle=None, materials=()):
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    bm.free()
    for m in materials:
        me.materials.append(m)
    obj = bpy.data.objects.new(name, me)
    link(obj)
    if smooth_angle is not None:
        shade_smooth(obj, smooth_angle)
    return obj


def shade_smooth(obj, angle_deg=35.0):
    me = obj.data
    for p in me.polygons:
        p.use_smooth = True
    if BLENDER_4_1:
        try:
            me.set_sharp_from_angle(angle=math.radians(angle_deg))
        except AttributeError:
            pass
    else:
        me.use_auto_smooth = True
        me.auto_smooth_angle = math.radians(angle_deg)


def shadow_catcher(size_mm, material=None, z=0.0):
    bm = bmesh.new()
    bmesh.ops.create_grid(bm, x_segments=1, y_segments=1, size=size_mm / 2.0)
    obj = mesh_object("catcher", bm, materials=[material] if material else ())
    obj.location.z = z
    obj.is_shadow_catcher = True
    return obj


def lathe(name, profile, segments=128, materials=(), mat_fn=None, smooth_angle=30.0):
    """Spin a (r, z) profile (from the axis outwards and upwards) around Z.

    mat_fn(i) gives the material index of the faces generated from profile segment i.
    """
    bm = bmesh.new()
    rings = []
    for k in range(segments):
        a = 2.0 * math.pi * k / segments
        ca, sa = math.cos(a), math.sin(a)
        ring = []
        for (r, z) in profile:
            ring.append(bm.verts.new((r * ca, r * sa, z)))
        rings.append(ring)
    n = len(profile)
    for k in range(segments):
        r0, r1 = rings[k], rings[(k + 1) % segments]
        for i in range(n - 1):
            vs = [r0[i], r1[i], r1[i + 1], r0[i + 1]]
            if profile[i][0] < 1e-6 and profile[i + 1][0] < 1e-6:
                continue
            if profile[i][0] < 1e-6:
                vs = [r0[i], r1[i + 1], r0[i + 1]]
            elif profile[i + 1][0] < 1e-6:
                vs = [r0[i], r1[i], r0[i + 1]]
            try:
                f = bm.faces.new(vs)
            except ValueError:
                continue
            if mat_fn:
                f.material_index = mat_fn(i)
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-5)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    return mesh_object(name, bm, smooth_angle=smooth_angle, materials=materials)


def fillet(p0, corner, p1, radius, steps=6):
    """Points that round the corner between segments p0-corner and corner-p1 (2D tuples)."""
    c = Vector(corner)
    a = (Vector(p0) - c)
    b = (Vector(p1) - c)
    la, lb = a.length, b.length
    if la < 1e-9 or lb < 1e-9 or radius <= 0:
        return [corner]
    a.normalize(); b.normalize()
    ang = a.angle(b)
    if ang < 1e-4 or abs(ang - math.pi) < 1e-4:
        return [corner]
    d = radius / math.tan(ang / 2.0)
    d = min(d, la * 0.49, lb * 0.49)
    r = d * math.tan(ang / 2.0)
    s0 = c + a * d
    s1 = c + b * d
    bis = (a + b).normalized()
    center = c + bis * (r / math.sin(ang / 2.0))
    v0 = s0 - center
    v1 = s1 - center
    a0 = math.atan2(v0.y, v0.x)
    a1 = math.atan2(v1.y, v1.x)
    da = a1 - a0
    while da > math.pi:
        da -= 2 * math.pi
    while da < -math.pi:
        da += 2 * math.pi
    pts = []
    for i in range(steps + 1):
        t = a0 + da * i / steps
        pts.append((center.x + r * math.cos(t), center.y + r * math.sin(t)))
    return pts


def rounded_profile(points, radii, steps=6):
    """Apply fillets to a 2D polyline. radii[i] rounds points[i] (ends are never rounded)."""
    out = [points[0]]
    for i in range(1, len(points) - 1):
        r = radii[i] if i < len(radii) else 0
        if r > 0:
            out.extend(fillet(points[i - 1], points[i], points[i + 1], r, steps))
        else:
            out.append(points[i])
    out.append(points[-1])
    return out


def rounded_rect_points(w, h, r, steps=8):
    """Closed outline of a rounded rectangle centred at the origin (counter-clockwise)."""
    r = max(0.0, min(r, w / 2.0, h / 2.0))
    hw, hh = w / 2.0, h / 2.0
    pts = []
    corners = [(hw - r, hh - r, 0.0), (-hw + r, hh - r, 90.0), (-hw + r, -hh + r, 180.0), (hw - r, -hh + r, 270.0)]
    for (cx, cy, start) in corners:
        for i in range(steps + 1):
            a = math.radians(start + 90.0 * i / steps)
            pts.append((cx + r * math.cos(a), cy + r * math.sin(a)))
    return pts


def rounded_box(name, w, h, depth, radius, bevel=0.0, z0=0.0, materials=(), steps=8, bevel_segments=4):
    """A rounded-rectangle prism from z0 to z0 + depth, optionally with a bevel on the top edge."""
    bm = bmesh.new()
    pts = rounded_rect_points(w, h, radius, steps)
    bottom = [bm.verts.new((x, y, z0)) for (x, y) in pts]
    top = [bm.verts.new((x, y, z0 + depth)) for (x, y) in pts]
    n = len(pts)
    bm.faces.new(list(reversed(bottom)))
    bm.faces.new(top)
    for i in range(n):
        j = (i + 1) % n
        bm.faces.new([bottom[i], bottom[j], top[j], top[i]])
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    obj = mesh_object(name, bm, materials=materials)
    if bevel > 0:
        mod = obj.modifiers.new("bevel", 'BEVEL')
        mod.width = bevel
        mod.segments = bevel_segments
        mod.limit_method = 'ANGLE'
        mod.angle_limit = math.radians(50)
        mod.harden_normals = False
    shade_smooth(obj, 40)
    return obj


def hex_to_rgb(h, linear=True):
    h = h.lstrip('#')
    if len(h) == 8:   # AARRGGBB from skins
        h = h[2:]
    r, g, b = (int(h[i:i + 2], 16) / 255.0 for i in (0, 2, 4))
    if not linear:
        return (r, g, b)

    def lin(c):
        return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
    return (lin(r), lin(g), lin(b))


def render_to(path):
    s = bpy.context.scene
    s.render.filepath = path
    bpy.ops.render.render(write_still=True)
