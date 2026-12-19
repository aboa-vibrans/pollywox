"""Procedural, parametric materials (Cycles, Blender 4.x Principled BSDF).

A material spec is a dict such as
    {"preset": "aluminium", "color": "#c9ccd1", "roughness": 0.22, "brushed": 0.9}
Presets: plastic, rubber, aluminium, anodized, steel, chrome, powder, bakelite,
translucent, ink, emission. Unknown keys are ignored; every key has a default.
"""

import bpy

from .common import hex_to_rgb

PRESETS = {
    "plastic":     dict(metallic=0.0, roughness=0.4, specular=0.5, coat=0.0, micro=0.08, microScale=900.0),
    "rubber":      dict(metallic=0.0, roughness=0.62, specular=0.35, sheen=0.25, micro=0.18, microScale=1400.0),
    "aluminium":   dict(metallic=1.0, roughness=0.25, brushed=0.8, micro=0.12),
    "anodized":    dict(metallic=1.0, roughness=0.35, brushed=0.5, micro=0.08),
    "steel":       dict(metallic=1.0, roughness=0.3, brushed=0.0, micro=0.05),
    "chrome":      dict(metallic=1.0, roughness=0.06, brushed=0.0, micro=0.0),
    "powder":      dict(metallic=0.0, roughness=0.6, specular=0.45, micro=0.25, microScale=60.0),
    "bakelite":    dict(metallic=0.0, roughness=0.16, specular=0.6, coat=0.6, coatRoughness=0.05, micro=0.03),
    "translucent": dict(metallic=0.0, roughness=0.45, specular=0.4, subsurface=1.0, transmission=0.0, micro=0.08),
    "ink":         dict(metallic=0.0, roughness=0.5, specular=0.45, micro=0.0),
    "emission":    dict(metallic=0.0, roughness=0.5, emissionStrength=1.0),
}


class NodeBuilder:
    """Tiny helper for writing node trees in code."""

    def __init__(self, tree):
        self.tree = tree
        self.nodes = tree.nodes
        self.links = tree.links

    def node(self, kind, inputs=None, **props):
        n = self.nodes.new(kind)
        for k, v in props.items():
            setattr(n, k, v)
        for k, v in (inputs or {}).items():
            self.set(n.inputs[k], v)
        return n

    def set(self, sock, value):
        if value is None:
            return
        if isinstance(value, bpy.types.NodeSocket):
            self.links.new(value, sock)
        else:
            if isinstance(value, (tuple, list)) and len(value) == 3 and getattr(sock, 'type', '') == 'RGBA':
                value = (value[0], value[1], value[2], 1.0)
            sock.default_value = value

    def math(self, op, a, b=None, clamp=False):
        n = self.node('ShaderNodeMath', operation=op, use_clamp=clamp)
        self.set(n.inputs[0], a)
        if b is not None:
            self.set(n.inputs[1], b)
        return n.outputs[0]

    def vmath(self, op, a, b=None):
        n = self.node('ShaderNodeVectorMath', operation=op)
        self.set(n.inputs[0], a)
        if b is not None:
            self.set(n.inputs[1], b)
        return n.outputs['Value'] if op in ('LENGTH', 'DOT_PRODUCT', 'DISTANCE') else n.outputs['Vector']

    def obj_coords(self):
        return self.node('ShaderNodeTexCoord').outputs['Object']

    def xyz(self, vec):
        n = self.node('ShaderNodeSeparateXYZ')
        self.set(n.inputs[0], vec)
        return n.outputs['X'], n.outputs['Y'], n.outputs['Z']

    def combine(self, x, y, z):
        n = self.node('ShaderNodeCombineXYZ')
        self.set(n.inputs[0], x); self.set(n.inputs[1], y); self.set(n.inputs[2], z)
        return n.outputs[0]

    def smoothstep(self, edge0, edge1, x):
        n = self.node('ShaderNodeMapRange', interpolation_type='SMOOTHSTEP', clamp=True)
        self.set(n.inputs['Value'], x)
        self.set(n.inputs['From Min'], edge0)
        self.set(n.inputs['From Max'], edge1)
        self.set(n.inputs['To Min'], 0.0)
        self.set(n.inputs['To Max'], 1.0)
        return n.outputs['Result']

    def mix_shader(self, fac, a, b):
        n = self.node('ShaderNodeMixShader')
        self.set(n.inputs[0], fac)
        self.links.new(a, n.inputs[1])
        self.links.new(b, n.inputs[2])
        return n.outputs[0]

    def mix_color(self, fac, a, b, blend='MIX'):
        n = self.node('ShaderNodeMix', data_type='RGBA', blend_type=blend, clamp_factor=True)
        self.set(n.inputs['Factor'], fac)
        self.set(n.inputs[6], a)
        self.set(n.inputs[7], b)
        return n.outputs[2]

    def noise(self, vec, scale, detail=4.0, roughness=0.5):
        n = self.node('ShaderNodeTexNoise')
        self.set(n.inputs['Vector'], vec)
        n.inputs['Scale'].default_value = scale
        n.inputs['Detail'].default_value = detail
        n.inputs['Roughness'].default_value = roughness
        return n.outputs['Fac']

    def output(self, shader, displacement=None):
        out = self.node('ShaderNodeOutputMaterial')
        self.links.new(shader, out.inputs['Surface'])
        if displacement is not None:
            self.links.new(displacement, out.inputs['Displacement'])
        return out


def _spec(spec):
    spec = dict(spec or {})
    base = dict(PRESETS.get(spec.get("preset", "plastic"), PRESETS["plastic"]))
    base.update({k: v for k, v in spec.items() if v is not None})
    return base


def new_material(name):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    m.node_tree.nodes.clear()
    return m, NodeBuilder(m.node_tree)


def principled(nb, spec, tangent='radial', normal=None, color=None):
    """Build a Principled BSDF from a spec; returns its BSDF output socket."""
    s = _spec(spec)
    b = nb.node('ShaderNodeBsdfPrincipled')
    col = color if color is not None else hex_to_rgb(s.get("color", "#808080"))
    nb.set(b.inputs['Base Color'], col)
    b.inputs['Metallic'].default_value = float(s.get("metallic", 0.0))
    rough = s.get("roughness", 0.4)
    nb.set(b.inputs['Roughness'], rough)
    if 'Specular IOR Level' in b.inputs:
        b.inputs['Specular IOR Level'].default_value = float(s.get("specular", 0.5))
    if s.get("coat"):
        b.inputs['Coat Weight'].default_value = float(s["coat"])
        b.inputs['Coat Roughness'].default_value = float(s.get("coatRoughness", 0.05))
    if s.get("sheen"):
        b.inputs['Sheen Weight'].default_value = float(s["sheen"])
        b.inputs['Sheen Roughness'].default_value = 0.6
    if s.get("subsurface"):
        b.inputs['Subsurface Weight'].default_value = float(s["subsurface"])
        b.inputs['Subsurface Radius'].default_value = (1.2, 1.0, 0.8)
        b.inputs['Subsurface Scale'].default_value = 1.5
    if s.get("transmission"):
        b.inputs['Transmission Weight'].default_value = float(s["transmission"])
    brushed = float(s.get("brushed", 0.0))
    if brushed > 0 and s.get("metallic", 0) > 0.5:
        b.inputs['Anisotropic'].default_value = brushed
        if tangent == 'radial':
            t = nb.node('ShaderNodeTangent', direction_type='RADIAL', axis='Z')
            nb.links.new(t.outputs[0], b.inputs['Tangent'])
        else:
            nb.set(b.inputs['Tangent'], nb.combine(1.0, 0.0, 0.0))
    if s.get("emission"):
        nb.set(b.inputs['Emission Color'], hex_to_rgb(s["emission"]))
        b.inputs['Emission Strength'].default_value = float(s.get("emissionStrength", 1.0))
    if normal is not None:
        nb.links.new(normal, b.inputs['Normal'])
    return b.outputs[0]


def micro_bump(nb, spec, tangent='radial', strength_scale=1.0, extra_height=None, distance=0.02):
    """Surface micro detail: brushing grooves for metals, grain for plastics. Returns a Normal socket."""
    s = _spec(spec)
    amount = float(s.get("micro", 0.0)) * strength_scale
    height = None
    co = nb.obj_coords()
    if amount > 0:
        if float(s.get("brushed", 0.0)) > 0 and s.get("metallic", 0) > 0.5:
            if tangent == 'radial':
                x, y, _ = nb.xyz(co)
                r = nb.vmath('LENGTH', nb.combine(x, y, 0.0))
                # Concentric lathe grooves: noise along the radius only.
                height = nb.noise(nb.combine(nb.math('MULTIPLY', r, 1.0), 0.0, 0.0), 220.0, 6.0, 0.6)
            else:
                stretched = nb.node('ShaderNodeMapping')
                stretched.inputs['Scale'].default_value = (0.004, 1.0, 1.0)
                nb.set(stretched.inputs['Vector'], co)
                height = nb.noise(stretched.outputs[0], 60.0, 8.0, 0.65)
        else:
            height = nb.noise(co, float(s.get("microScale", 800.0)) / 100.0, 3.0, 0.55)
    if extra_height is not None:
        height = extra_height if height is None else nb.math('ADD', nb.math('MULTIPLY', height, 0.05), extra_height)
    if height is None:
        return None
    bump = nb.node('ShaderNodeBump')
    bump.inputs['Strength'].default_value = min(1.0, max(amount, 0.05) if extra_height is None else 1.0)
    bump.inputs['Distance'].default_value = distance
    nb.set(bump.inputs['Height'], height)
    return bump.outputs['Normal']


def simple(name, spec, tangent='radial'):
    """A material made from one spec (with its micro detail)."""
    m, nb = new_material(name)
    normal = micro_bump(nb, spec, tangent)
    nb.output(principled(nb, spec, tangent, normal))
    return m


def emission(name, color, strength=1.0):
    m, nb = new_material(name)
    e = nb.node('ShaderNodeEmission')
    nb.set(e.inputs['Color'], color if isinstance(color, tuple) else hex_to_rgb(color))
    e.inputs['Strength'].default_value = strength
    nb.output(e.outputs[0])
    return m


def holdout(name="holdout"):
    m, nb = new_material(name)
    h = nb.node('ShaderNodeHoldout')
    nb.output(h.outputs[0])
    return m
