"""JES-16 (jes68k) Rev 0.1 -- exploded 6-layer PCB stackup showcase (Blender 5.2 LTS, Cycles / Metal GPU).

Run inside live Blender (from the repository root):
    exec(open('blender/build_6layer_exploded.py').read(), {'__name__': '__main__'})

Optional globals (pass in the exec dict):
    JES_RENDER  = 'both' | 'hero' | 'closeup' | 'none'    (default 'both')
    JES_PCT     = render resolution percentage            (default 100)
    JES_SAMPLES = Cycles samples override                 (default 96)
"""
import importlib.util
import json
import math
import os

import bpy
import bmesh
from bpy_extras.object_utils import world_to_camera_view
from mathutils import Vector, Matrix, geometry

G = globals()
ROOT = G.get('JES_ROOT') or (os.path.dirname(os.path.dirname(os.path.abspath(__file__))) if '__file__' in G else os.getcwd())
BL = ROOT + '/blender'
LAYER_DIR = BL + '/assets/layers/'
GLB = BL + '/assets/jes16_rev01.glb'
BLEND_OUT = BL + '/jes16_6layer_exploded.blend'
HERO_OUT = BL + '/renders/jes16_6layer_iso_hero.png'
CLOSE_OUT = BL + '/renders/jes16_6layer_detail_closeup.png'
RENDER_MODE = G.get('JES_RENDER', 'both')
RENDER_PCT = int(G.get('JES_PCT', 100))
SAMPLES = int(G.get('JES_SAMPLES', 112))

META = json.load(open(LAYER_DIR + 'board_meta.json'))

# ----------------------------------------------------------------------------------------------
# constants
# ----------------------------------------------------------------------------------------------
W, D, CR = 0.1500, 0.1280, 0.0030
T_SLAB = 0.0010
BEVEL = 0.0002
HOLE_R = 0.0016
COLLAR_R = 0.0031
DZ = 0.028
SEAT_Z = 0.00156          # PCB top component seat inside the GLB
GLB_CENTER = (0.1000, -0.1040)

_LS = META.get('layer_stats', {})
_L1_TRK = _LS.get('F.Cu', {}).get('tracks', 3080)
_L3_TRK = _LS.get('In2.Cu', {}).get('tracks', 2108)
_L4_TRK = _LS.get('In3.Cu', {}).get('tracks', 2560)
LAYERS = [  # key, label, kicad name, z
    dict(k='L6', name='L6 · B.Cu', tag='L6  B.CU', z=0.010, line2='BOTTOM SIGNAL, BT 5.2 & +5V / +1.1V ZONES'),
    dict(k='L5', name='L5 · In4.Cu', tag='L5  IN4.CU', z=0.046, line2='SOLID +3.3V POWER PLANE (RF KEEPOUT)'),
    dict(k='L4', name='L4 · In3.Cu', tag='L4  IN3.CU', z=0.082, line2=f'INNER SIGNAL 2 — ECP5 / HDMI / LAN ({_L4_TRK:,})'),
    dict(k='L3', name='L3 · In2.Cu', tag='L3  IN2.CU', z=0.118, line2=f'INNER SIGNAL 1 — 68030 BUS & SDRAM ({_L3_TRK:,})'),
    dict(k='L2', name='L2 · In1.Cu', tag='L2  IN1.CU', z=0.154, line2='SOLID GND REFERENCE PLANE (RF KEEPOUT)'),
    dict(k='L1', name='L1 · F.Cu', tag='L1  F.CU', z=0.190, line2=f'TOP SIGNAL, RM2 BT 5.2 & 3D PARTS ({_L1_TRK:,})'),
]
LBY = {l['k']: l for l in LAYERS}
# collapsed (real ~1.6 mm) stack: slab z-scale 0.2 (0.28 mm) pitched at 0.3 mm
COLLAPSED_Z = {'L6': 0.00080, 'L5': 0.00110, 'L4': 0.00140, 'L3': 0.00170, 'L2': 0.00200, 'L1': 0.00230}
COLL_ZS = 0.2
F_EXPLODED, F_COLLAPSED = 1, 30


def srgb2lin(c):
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def hex_lin(h):
    h = h.lstrip('#')
    return tuple(srgb2lin(int(h[i:i + 2], 16) / 255) for i in (0, 2, 4)) + (1.0,)


def rgba(c):
    return (c[0], c[1], c[2], 1.0)


# ----------------------------------------------------------------------------------------------
# scene reset
# ----------------------------------------------------------------------------------------------
def reset_scene():
    for o in list(bpy.data.objects):
        bpy.data.objects.remove(o, do_unlink=True)
    for coll in (bpy.data.meshes, bpy.data.curves, bpy.data.cameras, bpy.data.lights, bpy.data.materials,
                 bpy.data.images, bpy.data.fonts, bpy.data.actions):
        for d in list(coll):
            coll.remove(d)
    for c in list(bpy.data.collections):
        bpy.data.collections.remove(c)


reset_scene()
scene = bpy.context.scene
scene.unit_settings.system = 'METRIC'
scene.unit_settings.scale_length = 1.0
scene.frame_start, scene.frame_end = F_EXPLODED, F_COLLAPSED
scene.frame_set(F_EXPLODED)


def link(o, coll=None):
    (coll or scene.collection).objects.link(o)
    return o


def new_empty(name, loc=(0, 0, 0), parent=None):
    e = bpy.data.objects.new(name, None)
    e.empty_display_type = 'PLAIN_AXES'
    e.empty_display_size = 0.005
    e.location = loc
    link(e)
    if parent:
        e.parent = parent
    return e


# ----------------------------------------------------------------------------------------------
# node helpers
# ----------------------------------------------------------------------------------------------
def N(nt, t, **kw):
    n = nt.nodes.new(t)
    for k, v in kw.items():
        setattr(n, k, v)
    return n


def put(sock, v):
    if isinstance(v, bpy.types.NodeSocket):
        sock.node.id_data.links.new(v, sock)
    else:
        sock.default_value = v


def sid(n, ident, out=False):
    coll = n.outputs if out else n.inputs
    return next(s for s in coll if s.identifier == ident)


def mixf(nt, fac, a, b):
    n = N(nt, 'ShaderNodeMix', data_type='FLOAT')
    put(sid(n, 'Factor_Float'), fac)
    put(sid(n, 'A_Float'), a)
    put(sid(n, 'B_Float'), b)
    return sid(n, 'Result_Float', True)


def mixc(nt, fac, a, b):
    n = N(nt, 'ShaderNodeMix', data_type='RGBA')
    put(sid(n, 'Factor_Float'), fac)
    put(sid(n, 'A_Color'), a)
    put(sid(n, 'B_Color'), b)
    return sid(n, 'Result_Color', True)


def math_(nt, op, a, b=None, clamp=False):
    n = N(nt, 'ShaderNodeMath', operation=op)
    n.use_clamp = clamp
    put(n.inputs[0], a)
    if b is not None:
        put(n.inputs[1], b)
    return n.outputs[0]


def setin(node, name, v):
    try:
        node.inputs[name].default_value = v
    except Exception:
        pass


_images = {}


def load_img(fname):
    if fname in _images:
        return _images[fname]
    im = bpy.data.images.load(LAYER_DIR + fname, check_existing=False)
    im.colorspace_settings.name = 'Non-Color'
    im.alpha_mode = 'STRAIGHT'
    _images[fname] = im
    return im


def mask_node(nt, uv_out, fname, lo=0.30, hi=0.70):
    """crisp 0..1 mask from the PNG alpha channel (white/opaque = copper / ink / exposed)."""
    t = N(nt, 'ShaderNodeTexImage', interpolation='Linear', extension='EXTEND', image=load_img(fname))
    nt.links.new(uv_out, t.inputs['Vector'])
    mr = N(nt, 'ShaderNodeMapRange')
    mr.clamp = True
    mr.inputs['From Min'].default_value = lo
    mr.inputs['From Max'].default_value = hi
    nt.links.new(t.outputs['Alpha'], mr.inputs['Value'])
    return mr.outputs['Result']


def new_mat(name):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    for n in list(nt.nodes):
        nt.nodes.remove(n)
    return m, nt


def finish_surface(nt, bsdf, alpha):
    """Mix(Transparent, Principled) driven by alpha -> Material Output."""
    tr = N(nt, 'ShaderNodeBsdfTransparent')
    mix = N(nt, 'ShaderNodeMixShader')
    put(mix.inputs[0], alpha)
    nt.links.new(tr.outputs[0], mix.inputs[1])
    nt.links.new(bsdf.outputs[0], mix.inputs[2])
    out = N(nt, 'ShaderNodeOutputMaterial')
    nt.links.new(mix.outputs[0], out.inputs['Surface'])


def layer_material(spec):
    m, nt = new_mat('MAT_' + spec['k'])
    uv = N(nt, 'ShaderNodeTexCoord').outputs['UV']
    b = N(nt, 'ShaderNodeBsdfPrincipled')
    bump_strength = spec.get('bump', 0.35)
    if spec['k'] == 'L1':
        # 100% opaque glossy emerald soldermask, single-layer silkscreen, ENIG gold pads
        mcu = mask_node(nt, uv, 'L1_F_Cu.png')
        mpad = mask_node(nt, uv, 'F_Mask.png')
        msilk = mask_node(nt, uv, 'F_Silkscreen.png')
        col = mixc(nt, mcu, rgba(spec['fr4']), rgba((0.006, 0.062, 0.022)))   # copper faintly visible under mask
        col = mixc(nt, mpad, col, rgba((0.96, 0.70, 0.16)))
        col = mixc(nt, msilk, col, rgba((0.96, 0.96, 0.94)))
        metal = math_(nt, 'MULTIPLY', mpad, 0.96)
        metal = math_(nt, 'MULTIPLY', metal, math_(nt, 'SUBTRACT', 1.0, msilk))
        rough = mixf(nt, mpad, 0.34, 0.24)
        rough = mixf(nt, msilk, rough, 0.48)
        alpha = None
        bump_h = math_(nt, 'MAXIMUM', math_(nt, 'MAXIMUM', mcu, mpad), msilk)
        bump_strength = 0.25
        coat = 0.18
        emis = math_(nt, 'MULTIPLY', msilk, 0.22)
    else:
        mk = mask_node(nt, uv, spec['img'])
        col = mixc(nt, mk, rgba(spec['fr4']), rgba(spec['cu']))
        metal = math_(nt, 'MULTIPLY', mk, spec['metal'])
        if spec.get('brushed'):
            # anisotropic brushed-metal roughness: noise stretched (40, 600, 40) in board space
            mp = N(nt, 'ShaderNodeMapping', vector_type='POINT')
            mp.inputs['Scale'].default_value = (40, 600, 40)
            nt.links.new(uv, mp.inputs['Vector'])
            nz = N(nt, 'ShaderNodeTexNoise', noise_dimensions='3D')
            nz.inputs['Scale'].default_value = 1.0
            nz.inputs['Detail'].default_value = 3.0
            nt.links.new(mp.outputs['Vector'], nz.inputs['Vector'])
            mr = N(nt, 'ShaderNodeMapRange')
            mr.clamp = True
            mr.inputs['From Min'].default_value = 0.30
            mr.inputs['From Max'].default_value = 0.70
            mr.inputs['To Min'].default_value = 0.18
            mr.inputs['To Max'].default_value = 0.30
            nt.links.new(nz.outputs['Fac'], mr.inputs['Value'])
            rough = mixf(nt, mk, spec.get('rough_empty', 0.16), mr.outputs['Result'])
        else:
            rough = mixf(nt, mk, spec.get('rough_empty', 0.16), spec['rough'])
        alpha = None if spec.get('opaque') else mixf(nt, mk, spec['a_empty'], spec['a_cu'])
        bump_h = mk
        coat = spec.get('coat', 0.0)
        emis = math_(nt, 'MULTIPLY', mk, spec['emis']) if spec.get('emis') else None
    put(b.inputs['Base Color'], col)
    put(b.inputs['Metallic'], metal)
    put(b.inputs['Roughness'], rough)
    setin(b, 'Coat Weight', coat)
    setin(b, 'Coat Roughness', 0.22 if spec['k'] in ('L1', 'L6') else 0.05)
    setin(b, 'Specular IOR Level', spec.get('ior', 0.42 if spec['k'] in ('L1', 'L6') else 0.28))
    if emis is not None:
        put(b.inputs['Emission Color'], rgba(spec.get('emis_col', spec.get('cu', (1, 1, 1)))))
        put(b.inputs['Emission Strength'], emis)
    bump = N(nt, 'ShaderNodeBump')
    bump.inputs['Strength'].default_value = bump_strength
    bump.inputs['Distance'].default_value = 0.00015
    put(bump.inputs['Height'], bump_h)
    nt.links.new(bump.outputs['Normal'], b.inputs['Normal'])
    if alpha is None:
        out = N(nt, 'ShaderNodeOutputMaterial')
        nt.links.new(b.outputs[0], out.inputs['Surface'])
    else:
        finish_surface(nt, b, alpha)
    return m


def rim_material(name, color, emit=0.12, a_side=0.92, a_under=None):
    """Untextured satin FR-4 edge/underside. a_under (if given) is the alpha of flat (|n.z|>0.5) faces."""
    m, nt = new_mat(name)
    b = N(nt, 'ShaderNodeBsdfPrincipled')
    b.inputs['Base Color'].default_value = rgba(color)
    b.inputs['Roughness'].default_value = 0.18
    if a_under is None:
        setin(b, 'Alpha', a_side)
    else:
        g = N(nt, 'ShaderNodeNewGeometry')
        sep = N(nt, 'ShaderNodeSeparateXYZ')
        nt.links.new(g.outputs['Normal'], sep.inputs['Vector'])
        flat = math_(nt, 'GREATER_THAN', math_(nt, 'ABSOLUTE', sep.outputs['Z']), 0.5)
        nt.links.new(mixf(nt, flat, a_side, a_under), b.inputs['Alpha'])
    setin(b, 'Coat Weight', 0.4)
    b.inputs['Emission Color'].default_value = rgba(color)
    b.inputs['Emission Strength'].default_value = emit
    out = N(nt, 'ShaderNodeOutputMaterial')
    nt.links.new(b.outputs[0], out.inputs['Surface'])
    return m


def simple_mat(name, color, metal=0.0, rough=0.4, emit=0.0, emit_col=None, alpha=1.0):
    m, nt = new_mat(name)
    b = N(nt, 'ShaderNodeBsdfPrincipled')
    b.inputs['Base Color'].default_value = rgba(color)
    b.inputs['Metallic'].default_value = metal
    b.inputs['Roughness'].default_value = rough
    if emit:
        b.inputs['Emission Color'].default_value = rgba(emit_col or color)
        b.inputs['Emission Strength'].default_value = emit
    out = N(nt, 'ShaderNodeOutputMaterial')
    nt.links.new(b.outputs[0], out.inputs['Surface'])
    return m


def emission_mat(name, color, strength):
    m, nt = new_mat(name)
    e = N(nt, 'ShaderNodeEmission')
    e.inputs['Color'].default_value = color
    e.inputs['Strength'].default_value = strength
    out = N(nt, 'ShaderNodeOutputMaterial')
    nt.links.new(e.outputs[0], out.inputs['Surface'])
    return m


LAYER_SPECS = {
    'L1': dict(k='L1', fr4=(0.004, 0.048, 0.016), emis_col=(0.96, 0.96, 0.94)),
    # L2 / L5: solid brushed electroplated copper planes; anti-pads = dark transparent FR-4 glass
    'L2': dict(k='L2', img='L2_In1_Cu.png', cu=(0.86, 0.34, 0.14), metal=0.96, rough=0.30, fr4=(0.01, 0.04, 0.025),
               a_empty=0.10, a_cu=1.0, brushed=True, bump=0.08),
    # L3 / L4: translucent emerald / smoked-obsidian glass with gleaming opaque metallic tracks
    'L3': dict(k='L3', img='L3_In2_Cu.png', cu=(1.0, 0.72, 0.18), metal=0.95, rough=0.18, fr4=(0.004, 0.036, 0.020),
               a_empty=0.46, a_cu=1.0, emis=0.42, bump=0.10, rough_empty=0.32),
    'L4': dict(k='L4', img='L4_In3_Cu.png', cu=(1.0, 0.44, 0.12), metal=0.95, rough=0.18, fr4=(0.020, 0.015, 0.010),
               a_empty=0.46, a_cu=1.0, emis=0.42, bump=0.10, rough_empty=0.32),
    'L5': dict(k='L5', img='L5_In4_Cu.png', cu=(0.94, 0.58, 0.18), metal=0.96, rough=0.30, fr4=(0.01, 0.04, 0.025),
               a_empty=0.10, a_cu=1.0, brushed=True, bump=0.08),
    'L6': dict(k='L6', img='L6_B_Cu.png', cu=(0.96, 0.70, 0.16), metal=0.96, rough=0.24, fr4=(0.004, 0.048, 0.016),
               a_empty=1.0, a_cu=1.0, rough_empty=0.34, coat=0.18, opaque=True, bump=0.25),
}
# muted satin glass-epoxy edge tones (deliberately dimmer than the copper inside)
RIM_COL = {'L1': (0.025, 0.14, 0.07), 'L2': (0.16, 0.10, 0.07), 'L3': (0.05, 0.13, 0.08), 'L4': (0.14, 0.11, 0.06),
           'L5': (0.16, 0.12, 0.06), 'L6': (0.025, 0.13, 0.07)}
# (side alpha, underside alpha): outer layers fully opaque, inner layers see-through underneath so L2/L5 anti-pads pop
RIM_ALPHA = {'L1': (1.0, 1.0), 'L6': (1.0, 1.0), 'L2': (0.9, 0.10), 'L3': (0.9, 0.10), 'L4': (0.9, 0.10), 'L5': (0.9, 0.10)}


# ----------------------------------------------------------------------------------------------
# geometry helpers
# ----------------------------------------------------------------------------------------------
def poly_area(p):
    return 0.5 * sum(p[i][0] * p[(i + 1) % len(p)][1] - p[(i + 1) % len(p)][0] * p[i][1] for i in range(len(p)))


def rounded_rect(w, d, r, seg=16):
    cx, cy = w / 2 - r, d / 2 - r
    pts = []
    for (sx, sy, a0) in ((1, -1, -90), (1, 1, 0), (-1, 1, 90), (-1, -1, 180)):
        for i in range(seg + 1):
            a = math.radians(a0 + 90 * i / seg)
            pts.append((sx * cx + r * math.cos(a), sy * cy + r * math.sin(a)))
    return pts


def circle(cx, cy, r, seg=64):
    return [(cx + r * math.cos(2 * math.pi * i / seg), cy + r * math.sin(2 * math.pi * i / seg)) for i in range(seg)]


def make_prism(name, outer, holes, thick, bevel, rim_split=False):
    """Extruded polygon-with-holes centred on z=0, bevelled. UVs planar over the W x D board."""
    if poly_area(outer) < 0:
        outer = outer[::-1]
    holes = [h if poly_area(h) < 0 else h[::-1] for h in holes]
    rings = [outer] + holes
    flat = []
    spans = []
    for r in rings:
        spans.append((len(flat), len(r)))
        flat += r
    tris = geometry.tessellate_polygon([[Vector((x, y, 0)) for x, y in r] for r in rings])
    bm = bmesh.new()
    h2 = thick / 2
    vt = [bm.verts.new((x, y, h2)) for x, y in flat]
    vb = [bm.verts.new((x, y, -h2)) for x, y in flat]
    for a, b, c in tris:
        pa, pb, pc = flat[a], flat[b], flat[c]
        cross = (pb[0] - pa[0]) * (pc[1] - pa[1]) - (pb[1] - pa[1]) * (pc[0] - pa[0])
        if cross < 0:
            b, c = c, b
        bm.faces.new((vt[a], vt[b], vt[c]))
        bm.faces.new((vb[a], vb[c], vb[b]))
    for s, n in spans:
        for i in range(n):
            j = s + (i + 1) % n
            i0 = s + i
            bm.faces.new((vb[i0], vb[j], vt[j], vt[i0]))
    bm.normal_update()
    edges = [e for e in bm.edges if len(e.link_faces) == 2 and e.link_faces[0].normal.dot(e.link_faces[1].normal) < 0.5]
    bmesh.ops.bevel(bm, geom=edges, offset=bevel, offset_type='OFFSET', segments=2, profile=0.5, affect='EDGES')
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
    uvl = bm.loops.layers.uv.new('UVMap')
    for f in bm.faces:
        f.smooth = False
        # slot 0 (copper / silkscreen) ONLY on top-facing polys; sides + underside -> slot 1 (untextured FR-4)
        f.material_index = 1 if (rim_split and f.normal.z <= 0.5) else 0
        for l in f.loops:
            c = l.vert.co
            l[uvl].uv = ((c.x + W / 2) / W, (c.y + D / 2) / D)
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    bm.free()
    o = bpy.data.objects.new(name, me)
    link(o)
    return o


def make_cyl_obj(name, segs_list, mat, seg=12):
    """segs_list: list of (p0, p1, radius). One joined mesh of capped cylinders."""
    bm = bmesh.new()
    for p0, p1, r in segs_list:
        p0, p1 = Vector(p0), Vector(p1)
        d = p1 - p0
        L = d.length
        mid = (p0 + p1) / 2
        rot = d.to_track_quat('Z', 'Y').to_matrix().to_4x4()
        mtx = Matrix.Translation(mid) @ rot
        bmesh.ops.create_cone(bm, cap_ends=True, cap_tris=False, segments=seg, radius1=r, radius2=r, depth=L, matrix=mtx)
    for f in bm.faces:
        f.smooth = True
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    bm.free()
    me.materials.append(mat)
    o = bpy.data.objects.new(name, me)
    link(o)
    return o


def make_sphere_obj(name, pts, r, mat):
    bm = bmesh.new()
    for p in pts:
        bmesh.ops.create_uvsphere(bm, u_segments=16, v_segments=10, radius=r, matrix=Matrix.Translation(p))
    for f in bm.faces:
        f.smooth = True
    me = bpy.data.meshes.new(name)
    bm.to_mesh(me)
    bm.free()
    me.materials.append(mat)
    o = bpy.data.objects.new(name, me)
    link(o)
    return o


# ----------------------------------------------------------------------------------------------
# 1) six slabs + collars
# ----------------------------------------------------------------------------------------------
holes_xy = [tuple(h['xy_m']) for h in META['mounting_holes']]
outline = rounded_rect(W, D, CR)
hole_polys = [circle(x, y, HOLE_R) for x, y in holes_xy]
mat_gold_enig = simple_mat('MAT_ENIG_Gold', (0.96, 0.74, 0.20), metal=0.98, rough=0.20)
slabs = {}
for L in LAYERS:
    k = L['k']
    s = make_prism('Slab_' + k, outline, hole_polys, T_SLAB, BEVEL, rim_split=True)
    s.name = 'Slab_' + L['name'].replace(' · ', '_').replace('.', '')
    s.data.materials.append(layer_material(LAYER_SPECS[k]))
    s.data.materials.append(rim_material('RIM_' + k, RIM_COL[k], a_side=RIM_ALPHA[k][0], a_under=RIM_ALPHA[k][1]))
    s.location = (0, 0, L['z'])
    s.pass_index = int(k[1])
    s.visible_shadow = (k == 'L6')   # only the bottom slab casts onto the floor; L1..L5 never shade the layers below
    slabs[k] = s
    # collars / registration rings seated on the slab top
    gold = k in ('L1', 'L6')
    ro, h = (COLLAR_R, 0.00016) if gold else (0.0026, 0.00010)
    for i, (x, y) in enumerate(holes_xy):
        ring = make_prism('Collar_%s_H%d' % (k, i + 1), circle(x, y, ro, 48), [circle(x, y, HOLE_R, 48)], h, 0.00004)
        ring.data.materials.append(mat_gold_enig if gold else rim_material('RING_' + k, RIM_COL[k], 0.35))
        ring.parent = s
        ring.visible_shadow = (k == 'L6')
        ring.location = (x, y, T_SLAB / 2 + h / 2)
        for v in ring.data.vertices:  # keep world-xy registration: mesh is built at absolute xy, shift back
            v.co.x -= x
            v.co.y -= y
print('[build] slabs + collars ok')

# ----------------------------------------------------------------------------------------------
# 2) GLB components
# ----------------------------------------------------------------------------------------------
Z_L1_TOP = LBY['L1']['z'] + T_SLAB / 2
pre = set(bpy.data.objects)
bpy.ops.import_scene.gltf(filepath=GLB)
imported = [o for o in bpy.data.objects if o not in pre]
tokens = ('_pcb', '_soldermask', '_copper', '_pad', '_via', '_silkscreen')
flat_layers = [o for o in imported if o.type == 'MESH' and any(t in o.data.name.lower() for t in tokens)]
_drop = [o for o in imported if o.type in ('CAMERA', 'LIGHT')] + flat_layers
_drop_names = [o.name for o in _drop]
_keep_names = [o.name for o in imported if o.name not in _drop_names]
for nm in _drop_names:
    bpy.data.objects.remove(bpy.data.objects[nm], do_unlink=True)
imported = [bpy.data.objects[nm] for nm in _keep_names]
comp_root = new_empty('Components_Root', (-GLB_CENTER[0], -GLB_CENTER[1], Z_L1_TOP - SEAT_Z))
comp_root.empty_display_size = 0.01
for o in imported:
    if o.parent is None:
        o.parent = comp_root
comp_meshes = [o for o in imported if o.type == 'MESH']
for o in comp_meshes:
    o.visible_shadow = False   # L1 components must not shade L2..L6
print('[build] GLB components: %d meshes, %d flat layers removed' % (len(comp_meshes), len(flat_layers)))


def classify_materials():
    seen = {}
    stats = {}
    for o in comp_meshes:
        dn = o.data.name.lower()
        for slot in o.material_slots:
            m = slot.material
            if not m or not m.use_nodes:
                continue
            p = next((n for n in m.node_tree.nodes if n.type == 'BSDF_PRINCIPLED'), None)
            if p is None or p.inputs['Base Color'].is_linked:
                continue
            r, g, b = p.inputs['Base Color'].default_value[:3]
            lum = 0.2126 * r + 0.7152 * g + 0.0722 * b
            chroma = max(r, g, b) - min(r, g, b)
            mx = max(r, g, b, 1e-6)
            is_moto = ('mc68030' in dn or 'mc68882' in dn)
            is_rm2 = ('rm2' in dn or 'rmc20452' in dn)
            if is_moto and b > r and b > g:
                cls = 'purple'
            elif is_rm2 and g > r and g > b and r < 0.18:
                cls = 'rm2_pcb'
            elif g > 0.4 and r < 0.15 and b < 0.15:
                cls = 'led_green'
            elif r > 0.78 and 0.3 < g < 0.5 and b < 0.05:
                cls = 'led_amber'
            elif b > 0.45 and r < 0.12 and g < 0.30 and ('led' in dn or 'c191' in dn or 'd_bt' in o.name.lower() or 'd_z80' in o.name.lower()):
                cls = 'led_blue'
            elif b > 0.35 and g > 0.18 and r < 0.10:
                cls = 'cisco_blue'
            elif r > 0.5 and g > 0.32 and b < 0.22 and (r - b) > 0.32:
                cls = 'gold'
            elif lum < 0.005:
                cls = 'cavity'
            elif lum < 0.14:
                cls = 'dark'
            elif lum >= 0.35 and (chroma < 0.08 or chroma / mx < 0.30):
                cls = 'nickel'
            elif chroma < 0.08:
                cls = 'steel'
            else:
                cls = 'other'
            if m.name in seen and seen[m.name] == cls:
                continue
            if m.name in seen and seen[m.name] != cls and cls != 'purple':
                continue
            seen[m.name] = cls
            stats[cls] = stats.get(cls, 0) + 1
            for nm, v in (('Emission Strength', 0.0),):
                setin(p, nm, v)
            if cls == 'gold':
                p.inputs['Base Color'].default_value = (0.95, 0.68, 0.16, 1)
                p.inputs['Metallic'].default_value = 0.95
                p.inputs['Roughness'].default_value = 0.24
            elif cls == 'purple':
                p.inputs['Base Color'].default_value = (0.11, 0.10, 0.16, 1)
                p.inputs['Metallic'].default_value = 0.0
                p.inputs['Roughness'].default_value = 0.50
            elif cls == 'cavity':
                p.inputs['Base Color'].default_value = (0.003, 0.003, 0.004, 1)
                p.inputs['Metallic'].default_value = 0.0
                p.inputs['Roughness'].default_value = 0.90
            elif cls == 'cisco_blue':
                p.inputs['Base Color'].default_value = (0.05, 0.34, 0.62, 1)
                p.inputs['Metallic'].default_value = 0.0
                p.inputs['Roughness'].default_value = 0.32
                setin(p, 'Emission Color', (0.08, 0.48, 0.85, 1))
                setin(p, 'Emission Strength', 0.18)
            elif cls == 'dark':
                if 'amphenol' in dn:
                    p.inputs['Base Color'].default_value = (0.068, 0.072, 0.082, 1)
                    p.inputs['Roughness'].default_value = 0.36
                else:
                    if lum < 0.03:
                        p.inputs['Base Color'].default_value = (0.022, 0.024, 0.028, 1)
                    p.inputs['Roughness'].default_value = 0.38
                p.inputs['Metallic'].default_value = 0.0
            elif cls in ('nickel',):
                p.inputs['Metallic'].default_value = 0.90
                p.inputs['Roughness'].default_value = 0.28
            elif cls == 'steel':
                p.inputs['Metallic'].default_value = 0.85
                p.inputs['Roughness'].default_value = 0.35
            elif cls == 'rm2_pcb':
                p.inputs['Base Color'].default_value = (0.015, 0.135, 0.048, 1)
                p.inputs['Metallic'].default_value = 0.0
                p.inputs['Roughness'].default_value = 0.28
                setin(p, 'Coat Weight', 0.22)
            elif cls in ('led_green', 'led_amber', 'led_blue'):
                p.inputs['Metallic'].default_value = 0.0
                p.inputs['Roughness'].default_value = 0.10
                setin(p, 'Coat Weight', 0.5)
                if cls == 'led_blue':
                    p.inputs['Base Color'].default_value = (0.08, 0.42, 1.0, 1)
                    p.inputs['Emission Color'].default_value = (0.12, 0.52, 1.0, 1)
                    p.inputs['Emission Strength'].default_value = 0.85
                else:
                    p.inputs['Emission Color'].default_value = (r, g, b, 1)
                    p.inputs['Emission Strength'].default_value = 0.45
            else:
                p.inputs['Metallic'].default_value = 0.0
                p.inputs['Roughness'].default_value = 0.40
    return stats


print('[build] material classes:', classify_materials())

# ----------------------------------------------------------------------------------------------
# 3) guide rods + via pillars
# ----------------------------------------------------------------------------------------------
mat_ti = simple_mat('MAT_BrushedTitanium', (0.58, 0.60, 0.64), metal=1.0, rough=0.30)
rod_root = new_empty('GuideRods_Root')
Z_ROD0 = LBY['L6']['z'] - 0.0010
Z_ROD1 = LBY['L1']['z'] + 0.0012
# only the 4 corner M3 registration rods through H1..H4, flush from L6 to L1 (nothing poking out)
rods = make_cyl_obj('GuideRods', [((x, y, Z_ROD0), (x, y, Z_ROD1), 0.00038) for x, y in holes_xy], mat_ti, seg=16)
rods.parent = rod_root
rods.visible_shadow = False
# tiny bevelled titanium end-caps seated in the L1 / L6 corner gold rings
cap_bm = bmesh.new()
CAP_R, CAP_H = 0.0014, 0.0009
for x, y in holes_xy:
    for zc, flip in ((Z_ROD1 - CAP_H / 2, False), (Z_ROD0 + CAP_H / 2, True)):
        rot = Matrix.Rotation(math.pi, 4, 'X') if flip else Matrix.Identity(4)   # narrow (bevelled) end faces outward
        bmesh.ops.create_cone(cap_bm, cap_ends=True, cap_tris=False, segments=32, radius1=CAP_R, radius2=CAP_R * 0.78,
                              depth=CAP_H, matrix=Matrix.Translation((x, y, zc)) @ rot)
for f in cap_bm.faces:
    f.smooth = True
cap_me = bpy.data.meshes.new('GuideRodCaps')
cap_bm.to_mesh(cap_me)
cap_bm.free()
cap_me.materials.append(mat_ti)
caps = bpy.data.objects.new('GuideRodCaps', cap_me)
link(caps)
caps.parent = rod_root
caps.visible_shadow = False
print('[build] %d corner guide rods ok' % len(holes_xy))

# ----------------------------------------------------------------------------------------------
# 4) cameras (rotation first, so labels can billboard)
# ----------------------------------------------------------------------------------------------
def make_camera(name, lens, rx, ry):
    cd = bpy.data.cameras.new(name)
    cd.lens = lens
    cd.sensor_width = 36
    cd.clip_start, cd.clip_end = 0.01, 30
    cd.dof.use_dof = False
    co = bpy.data.objects.new(name, cd)
    link(co)
    co['res'] = (rx, ry)
    return co


def aim(cam, target, az, el, dist):
    az, el = math.radians(az), math.radians(el)
    d = Vector((math.sin(az) * math.cos(el), -math.cos(az) * math.cos(el), math.sin(el)))
    cam.location = Vector(target) + d * dist
    cam.rotation_euler = (Vector(target) - cam.location).to_track_quat('-Z', 'Y').to_euler()
    bpy.context.view_layer.update()


cam_hero = make_camera('Cam_01_6Layer_Iso_Hero', 95, 1920, 1350)
cam_close = make_camera('Cam_02_6Layer_Detail_Closeup', 90, 1500, 1350)
HERO_AZ, HERO_EL = -36, 25
HERO_T0 = (0.042, 0.0, 0.100)
aim(cam_hero, HERO_T0, HERO_AZ, HERO_EL, 1.6)
cam_q = cam_hero.matrix_world.to_quaternion()
cam_up = cam_q @ Vector((0, 1, 0))
_cr = cam_q @ Vector((1, 0, 0))
cam_right = Vector((_cr.x, _cr.y, 0.0)).normalized()   # horizontal screen-right

# ----------------------------------------------------------------------------------------------
# 5) callouts
# ----------------------------------------------------------------------------------------------
font = None
for fp in ('/System/Library/Fonts/Supplemental/Arial Bold.ttf', '/Library/Fonts/Arial Bold.ttf',
           '/System/Library/Fonts/Supplemental/Arial Narrow Bold.ttf'):
    if os.path.exists(fp):
        try:
            font = bpy.data.fonts.load(fp)
            break
        except Exception:
            pass
mat_leader = simple_mat('MAT_Leader', (0.92, 0.80, 0.52), metal=1.0, rough=0.22, emit=0.3)
mat_t1 = emission_mat('MAT_Text_Gold', hex_lin('#f5c65c'), 1.10)
mat_t2 = emission_mat('MAT_Text_White', hex_lin('#eef2f7'), 0.95)
ANCHOR = (0.0755, -0.061, 0.0)   # H4 corner = rightmost on screen; callout empty supplies Z
LEADER_LEN = 0.030
callouts = {}
callout_objs = []
label_objs = []


def make_text(name, body, size, mat, local_loc, parent):
    cu = bpy.data.curves.new(name, 'FONT')
    cu.body = body
    cu.size = size
    cu.extrude = 0.00025
    cu.align_x = 'LEFT'
    cu.align_y = 'CENTER'
    if font:
        cu.font = font
        cu.font_bold = font
    o = bpy.data.objects.new(name, cu)
    link(o)
    o.data.materials.append(mat)
    o.parent = parent
    o.location = local_loc
    o.rotation_mode = 'QUATERNION'
    o.rotation_quaternion = cam_q
    return o


for L in LAYERS:
    k = L['k']
    ce = new_empty('Callout_' + k, (0, 0, L['z']))
    callouts[k] = ce
    a0 = Vector(ANCHOR)
    a1 = a0 + cam_right * LEADER_LEN
    leader = make_cyl_obj('Leader_' + k, [(a0, a1, 0.00036)], mat_leader, seg=8)
    dot = make_sphere_obj('LeaderDot_' + k, [a0], 0.00075, mat_leader)
    base = a1 + cam_right * 0.004
    t1 = make_text('Label1_' + k, L['tag'], 0.0085, mat_t1, base + cam_up * 0.0050, ce)
    t2 = make_text('Label2_' + k, L['line2'], 0.0056, mat_t2, base - cam_up * 0.0052, ce)
    for o in (leader, dot):
        o.parent = ce
    for o in (leader, dot, t1, t2):
        o.visible_shadow = False
    callout_objs += [leader, dot, t1, t2]
    label_objs += [t1, t2]
bpy.context.view_layer.update()
print('[build] callouts ok')

# ----------------------------------------------------------------------------------------------
# 6) studio: cyclorama, world, lights
# ----------------------------------------------------------------------------------------------
def build_cyc():
    prof = [(0.05, 0.0)]
    FR = 2.6
    for i in range(1, 9):
        prof.append((FR * i / 8, 0.0))
    R = 1.2
    for i in range(1, 25):
        a = math.radians(90 * i / 24)
        prof.append((FR + R * math.sin(a), R - R * math.cos(a)))
    prof.append((FR + R, R + 2.0))
    prof.append((FR + R, R + 5.0))
    SEG = 128
    bm = bmesh.new()
    ring_v = []
    for r, z in prof:
        ring_v.append([bm.verts.new((r * math.cos(2 * math.pi * j / SEG), r * math.sin(2 * math.pi * j / SEG), z))
                       for j in range(SEG)])
    bm.faces.new(ring_v[0])
    for i in range(len(prof) - 1):
        for j in range(SEG):
            j2 = (j + 1) % SEG
            bm.faces.new((ring_v[i][j], ring_v[i][j2], ring_v[i + 1][j2], ring_v[i + 1][j]))
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
    for f in bm.faces:
        f.smooth = True
    me = bpy.data.meshes.new('Cyclorama')
    bm.to_mesh(me)
    bm.free()
    o = bpy.data.objects.new('Cyclorama', me)
    link(o)
    o.data.materials.append(simple_mat('MAT_Cyclorama', (0.038, 0.044, 0.058), rough=0.62))
    return o


build_cyc()
world = bpy.data.worlds.get('JES_World') or bpy.data.worlds.new('JES_World')
world.use_nodes = True
wn = world.node_tree
bg = next(n for n in wn.nodes if n.type == 'BACKGROUND')
wout = next(n for n in wn.nodes if n.type == 'OUTPUT_WORLD')
# studio softbox dome gradient (reflection-only for camera-hidden sky); camera rays see deep charcoal
tc = N(wn, 'ShaderNodeTexCoord')
sepw = N(wn, 'ShaderNodeSeparateXYZ')
wn.links.new(tc.outputs['Generated'], sepw.inputs['Vector'])
tilt = math_(wn, 'MULTIPLY', sepw.outputs['X'], 0.25)            # subtle diagonal tilt
zsum = math_(wn, 'ADD', sepw.outputs['Z'], tilt)
zmap = math_(wn, 'MULTIPLY_ADD', zsum, 0.5)                      # direction -1..1 -> 0..1
zmap.node.inputs[2].default_value = 0.5
ramp = N(wn, 'ShaderNodeValToRGB')
ramp.color_ramp.interpolation = 'B_SPLINE'
_cre = ramp.color_ramp.elements
_stops = [(0.00, (0.018, 0.022, 0.032, 1.0)), (0.48, (0.030, 0.036, 0.050, 1.0)),
          (0.78, (0.22, 0.24, 0.28, 1.0)), (0.96, (0.52, 0.54, 0.58, 1.0))]
_cre[0].position, _cre[0].color = _stops[0]
_cre[1].position, _cre[1].color = _stops[1]
for _p, _c in _stops[2:]:
    _e = _cre.new(_p)
    _e.color = _c
wn.links.new(zmap, ramp.inputs['Fac'])
wn.links.new(ramp.outputs['Color'], bg.inputs['Color'])
bg.inputs['Strength'].default_value = 0.65
bg_cam = N(wn, 'ShaderNodeBackground')
bg_cam.inputs['Color'].default_value = (0.025, 0.030, 0.042, 1)
bg_cam.inputs['Strength'].default_value = 1.0
lp = N(wn, 'ShaderNodeLightPath')
wmix = N(wn, 'ShaderNodeMixShader')
wn.links.new(lp.outputs['Is Camera Ray'], wmix.inputs[0])
wn.links.new(bg.outputs[0], wmix.inputs[1])
wn.links.new(bg_cam.outputs[0], wmix.inputs[2])
wn.links.new(wmix.outputs[0], wout.inputs['Surface'])
scene.world = world


def make_light(name, loc, target, energy, size, color):
    ld = bpy.data.lights.new(name, 'AREA')
    ld.energy = energy
    ld.shape = 'RECTANGLE'
    ld.size, ld.size_y = size
    ld.color = color
    lo = bpy.data.objects.new(name, ld)
    link(lo)
    lo.location = loc
    lo.rotation_euler = (Vector(target) - Vector(loc)).to_track_quat('-Z', 'Y').to_euler()
    return lo


CTR = (0.0, 0.0, 0.095)
# Pass 4 zero-glare rig: no light behind the board in the 15..48 deg elevation mirror cone opposite the camera
_lk = make_light('Light_Key', (-0.32, -0.34, 0.62), CTR, 5.2, (0.42, 0.34), (1.0, 0.96, 0.90))
_lk.data.spread = math.radians(95)
make_light('Light_SideRake_L', (-0.55, 0.18, 0.24), CTR, 3.0, (0.36, 0.24), (1.0, 0.93, 0.85))
make_light('Light_SideFill_R', (0.52, -0.18, 0.34), CTR, 2.0, (0.45, 0.32), (0.86, 0.92, 1.0))
make_light('Light_Overhead', (0.0, 0.06, 0.78), CTR, 2.2, (0.45, 0.45), (0.95, 0.97, 1.0))
LIGHT_RIG = new_empty('LightRig')   # rotated 180 deg for the rear shot so it gets the same zero-glare lighting
for _o in list(bpy.data.objects):
    if _o.type == 'LIGHT':
        _o.parent = LIGHT_RIG

# ----------------------------------------------------------------------------------------------
# 7) render settings
# ----------------------------------------------------------------------------------------------
scene.render.engine = 'CYCLES'
cy = scene.cycles
cy.samples = SAMPLES
cy.use_adaptive_sampling = True
cy.use_denoising = True
try:
    cy.denoiser = 'OPENIMAGEDENOISE'
except Exception:
    pass
cy.max_bounces = 10
cy.transparent_max_bounces = 24
cy.glossy_bounces = 8
cy.transmission_bounces = 8
cy.diffuse_bounces = 4
cy.sample_clamp_indirect = 10.0
scene.render.film_transparent = False
scene.render.image_settings.file_format = 'PNG'
scene.render.image_settings.color_depth = '8'
vs = scene.view_settings
vs.view_transform = 'AgX'
vs.exposure = -0.35
vs.gamma = 1.0
# the look enum introspection under-reports in Blender 5.x (lists only NONE) -> assign inside try/except
for cand_look in ('AgX - Punchy', 'Punchy', 'AgX - Medium High Contrast', 'Medium High Contrast'):
    try:
        vs.look = cand_look
        break
    except TypeError:
        continue
print('[build] look =', vs.look)
spec = importlib.util.spec_from_file_location('blender_gpu', ROOT + '/tools/blender_gpu.py')
gpu_mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gpu_mod)
print('[build] gpu:', gpu_mod.configure_cycles_gpu(scene))

# ----------------------------------------------------------------------------------------------
# 8) fit hero camera to the real content (stack + labels)
# ----------------------------------------------------------------------------------------------
def content_points(labels=True, comps=False):
    pts = []
    if comps:   # every L1 component incl. rear I/O ports (world-space bbox corners)
        for o in comp_meshes:
            mw = o.matrix_world
            pts += [mw @ Vector(c) for c in o.bound_box]
    for L in LAYERS:
        for sx in (-1, 1):
            for sy in (-1, 1):
                for dz in (-T_SLAB / 2, T_SLAB / 2):
                    pts.append(Vector((sx * W / 2, sy * D / 2, L['z'] + dz)))
    pts.append(Vector((0, 0, Z_L1_TOP + 0.018)))
    pts.append(Vector((0, 0, LBY['L6']['z'] - 0.006)))
    for o in (label_objs if labels else []):
        mw = o.matrix_world
        for c in o.bound_box:
            pts.append(mw @ Vector(c))
        w = o.dimensions.x or len(o.data.body) * o.data.size * 0.62
        pts.append(mw @ Vector((w, 0, 0)))
    return pts


def fit_camera(cam, az, el, target, margin=0.07, dist=1.6, iters=10, pts=None):
    target = Vector(target)
    pts = pts if pts is not None else content_points()
    rx, ry = cam['res']
    scene.render.resolution_x, scene.render.resolution_y = rx, ry
    for _ in range(iters):
        aim(cam, target, az, el, dist)
        ndc = [world_to_camera_view(scene, cam, p) for p in pts]
        x0, x1 = min(p.x for p in ndc), max(p.x for p in ndc)
        y0, y1 = min(p.y for p in ndc), max(p.y for p in ndc)
        fw = 2 * dist * math.tan(cam.data.angle_x / 2)
        fh = fw * ry / rx
        q = cam.matrix_world.to_quaternion()
        target += (q @ Vector((1, 0, 0))) * (((x0 + x1) / 2 - 0.5) * fw)
        target += (q @ Vector((0, 1, 0))) * (((y0 + y1) / 2 - 0.5) * fh)
        scale = max((x1 - x0) / (1 - 2 * margin), (y1 - y0) / (1 - 2 * margin))
        dist *= scale
    aim(cam, target, az, el, dist)
    ndc = [world_to_camera_view(scene, cam, p) for p in pts]
    print('[fit] %s target=%s dist=%.3f ndc x[%.3f,%.3f] y[%.3f,%.3f]' % (
        cam.name, tuple(round(v, 4) for v in target), dist, min(p.x for p in ndc), max(p.x for p in ndc),
        min(p.y for p in ndc), max(p.y for p in ndc)))


fit_camera(cam_hero, HERO_AZ, HERO_EL, HERO_T0)
# complete zero-crop rear-right 3/4 showcase: all 6 slabs + every L1 component / rear I/O port, 8% margins
CLOSE_AZ, CLOSE_EL = G.get('JES_CLOSE_AZ', 142), G.get('JES_CLOSE_EL', 26)
bpy.context.view_layer.update()
fit_camera(cam_close, CLOSE_AZ, CLOSE_EL, (0.0, 0.0, 0.10), margin=0.06, pts=content_points(False, True))

# ----------------------------------------------------------------------------------------------
# 9) animation: frame 1 exploded -> frame 30 collapsed (real 1.6 mm stack)
# ----------------------------------------------------------------------------------------------
def key(o, path, idx, f, v):
    getattr(o, path)[idx] = v
    o.keyframe_insert(path, index=idx, frame=f)


s_col = (COLLAPSED_Z['L1'] - COLLAPSED_Z['L6'] + 0.0) / (LBY['L1']['z'] - LBY['L6']['z'])
for L in LAYERS:
    k = L['k']
    s = slabs[k]
    key(s, 'location', 2, F_EXPLODED, L['z'])
    key(s, 'location', 2, F_COLLAPSED, COLLAPSED_Z[k])
    key(s, 'scale', 2, F_EXPLODED, 1.0)
    key(s, 'scale', 2, F_COLLAPSED, COLL_ZS)
    ce = callouts[k]
    key(ce, 'location', 2, F_EXPLODED, L['z'])
    key(ce, 'location', 2, F_COLLAPSED, COLLAPSED_Z[k])
    for i in range(3):
        key(ce, 'scale', i, F_EXPLODED, 1.0)
        key(ce, 'scale', i, F_COLLAPSED, 0.001)
top_col = COLLAPSED_Z['L1'] + T_SLAB / 2 * COLL_ZS
key(comp_root, 'location', 2, F_EXPLODED, Z_L1_TOP - SEAT_Z)
key(comp_root, 'location', 2, F_COLLAPSED, top_col - SEAT_Z)
for root, z0 in ((rod_root, Z_ROD0),):
    key(root, 'scale', 2, F_EXPLODED, 1.0)
    key(root, 'location', 2, F_EXPLODED, 0.0)
    sc = (COLLAPSED_Z['L1'] - COLLAPSED_Z['L6']) / (LBY['L1']['z'] - LBY['L6']['z'])
    key(root, 'scale', 2, F_COLLAPSED, sc)
    key(root, 'location', 2, F_COLLAPSED, COLLAPSED_Z['L6'] - z0 * sc)
scene.frame_set(F_EXPLODED)
print('[build] animation keyed (frame 1 exploded / frame 30 collapsed)')

# ----------------------------------------------------------------------------------------------
# 10) pack + save + render
# ----------------------------------------------------------------------------------------------
for im in bpy.data.images:
    if im.source == 'FILE' and not im.packed_file:
        im.pack()


def do_render(cam, path, show_labels):
    scene.frame_set(F_EXPLODED)
    scene.camera = cam
    rx, ry = cam['res']
    scene.render.resolution_x, scene.render.resolution_y = rx, ry
    scene.render.resolution_percentage = RENDER_PCT
    scene.render.filepath = path
    LIGHT_RIG.rotation_euler = (0, 0, 0 if show_labels else math.pi)
    bpy.context.view_layer.update()
    for o in callout_objs:
        o.hide_render = not show_labels
        o.hide_viewport = not show_labels
    os.makedirs(os.path.dirname(path), exist_ok=True)
    bpy.ops.render.render(write_still=True)
    print('[render] wrote', path)


scene.camera = cam_hero
scene.render.resolution_x, scene.render.resolution_y = cam_hero['res']
bpy.ops.wm.save_as_mainfile(filepath=BLEND_OUT, compress=True)
print('[build] saved', BLEND_OUT)

if RENDER_MODE in ('both', 'hero'):
    do_render(cam_hero, HERO_OUT, True)
if RENDER_MODE in ('both', 'closeup'):
    do_render(cam_close, CLOSE_OUT, False)
# leave the saved scene in its hero state: labels visible, hero camera, frame 1
LIGHT_RIG.rotation_euler = (0, 0, 0)
for o in callout_objs:
    o.hide_render = False
    o.hide_viewport = False
scene.camera = cam_hero
scene.render.resolution_x, scene.render.resolution_y = cam_hero['res']
scene.render.resolution_percentage = 100
scene.frame_set(F_EXPLODED)
bpy.ops.wm.save_as_mainfile(filepath=BLEND_OUT, compress=True)
print('[done]')
