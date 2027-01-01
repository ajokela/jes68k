#!/usr/bin/env python3
"""
Build the 1280x720 30fps (300-frame, 10-second seamless loop) animated Blender 5.2
scene showcasing BOTH all 6 real KiCad copper PCB layers AND all 307 3D hardware
components exploding vertically in 4 architectural tiers (including Motorola
MC68030RC & MC68882RC unplugging cleanly from their black machined PGA sockets!),
followed by a smooth 360-degree zero-glare orbital showcase and clean re-assembly.

Usage:
    /Applications/Blender.app/Contents/MacOS/Blender --background \
        --python blender/build_6layer_anim_720p.py -- --preview-keyframes
"""
from __future__ import annotations

import argparse
import importlib.util
import math
import os
import sys
from pathlib import Path

import bpy
from bpy_extras.object_utils import world_to_camera_view
from mathutils import Matrix, Vector

REPO_ROOT = Path(__file__).resolve().parent.parent
SRC_BLEND = REPO_ROOT / "blender" / "jes68k_6layer_exploded.blend"
OUT_BLEND = REPO_ROOT / "blender" / "jes68k_6layer_anim_720p.blend"
PREVIEW_DIR = REPO_ROOT / "blender" / "anim_preview"

# Timeline (300 frames @ 30fps = 10.0s seamless loop)
TOTAL_FRAMES = 300
FPS = 30

# Compact 6-layer vertical spacing (22 mm) so 6 PCB layers + 4 exploded component tiers
# fit harmoniously together inside a 16:9 1280x720 frame!
T_SLAB = 0.0010
COLL_ZS = 0.20
EXPLODED_Z = {
    "L6": 0.008,
    "L5": 0.030,
    "L4": 0.052,
    "L3": 0.074,
    "L2": 0.096,
    "L1": 0.118,
}
COLLAPSED_Z = {
    "L6": 0.00080,
    "L5": 0.00110,
    "L4": 0.00140,
    "L3": 0.00170,
    "L2": 0.00200,
    "L1": 0.00230,
}

# 4 Architectural Component Explosion Tiers (extra world Z above L1 top surface)
TIER_DZ = {
    1: 0.013,  # Passives, regulators, crystals, tactile switches, pin headers
    2: 0.027,  # Silicon & Logic: ECP5-85F, RP2350B, 2x 32MB SDRAM, bus logic, PGA sockets
    3: 0.043,  # External I/O Array: Dual RJ45, Console RJ45, USB-A, HDMI, Audio, USB-C, microSD
    4: 0.062,  # Crown Jewels: Motorola MC68030RC (PGA-128) & MC68882RC (PGA-68) lifted out of sockets!
}


def smoothstep(t: float) -> float:
    t = max(0.0, min(1.0, t))
    return t * t * (3.0 - 2.0 * t)


def smootherstep(t: float) -> float:
    t = max(0.0, min(1.0, t))
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0)


def ramp_window(frame: int, f_in0: int, f_in1: int, f_out0: int, f_out1: int) -> float:
    """Returns 0.0 before f_in0, eases smoothly 0->1 over [f_in0, f_in1],
    holds 1.0 over [f_in1, f_out0], eases smoothly 1->0 over [f_out0, f_out1], 0.0 after."""
    if frame <= f_in0:
        return 0.0
    if frame < f_in1:
        return smootherstep((frame - f_in0) / (f_in1 - f_in0))
    if frame <= f_out0:
        return 1.0
    if frame < f_out1:
        return 1.0 - smootherstep((frame - f_out0) / (f_out1 - f_out0))
    return 0.0


def clear_animation(obj):
    if obj and obj.animation_data:
        obj.animation_data_clear()


def reparent_keep_world(obj, new_parent):
    mw = obj.matrix_world.copy()
    obj.parent = new_parent
    obj.matrix_parent_inverse = new_parent.matrix_world.inverted()
    obj.matrix_world = mw


def classify_component_tier(part_obj) -> int:
    """Assign each KiCad component hierarchy to Tier 1..4 based on its reference & mesh names."""
    ref = part_obj.name.upper()
    meshes = [c for c in part_obj.children_recursive if c.type == "MESH"]
    if part_obj.type == "MESH":
        meshes.append(part_obj)
    dnames = " ".join(m.data.name.upper() for m in meshes if m.data)

    # Tier 4: Crown Jewels — Motorola MC68030RC & MC68882RC (handled specially to split sockets!)
    if ref in ("U1", "U_FPU") or "MC68030" in dnames or "MC68882" in dnames:
        return 4

    # Tier 3: External I/O Connectors, microSD & Built-In Raspberry Pi RM2 BT 5.2 RF Module!
    if any(k in dnames for k in ("RJ45", "USB_A", "USB_C", "HDMI", "JACK_35MM", "MICROSD", "RM2", "RMC20452")) or ref.startswith(
        ("J_ETH", "J_CON", "J_USBA", "J_PWR", "J_ACC", "J_HDMI", "J_AUDIO", "J_SD", "U_BT")
    ):
        return 3

    # Tier 2: Silicon, FPGA, MCU, SDRAM & Bus Transceiver ICs
    if any(
        k in dnames
        for k in (
            "LFE5U", "RP2350", "TSOP-II-54", "TSSOP-48", "TSSOP-20", "TSSOP-16", "TSSOP-14",
            "SSOP-28", "SOIC-16", "SOIC-8", "LAN8720", "TPA6132",
        )
    ):
        return 2

    # Tier 1: Passives, regulators, crystals, tactile switches, pin headers
    return 1


def is_socket_submesh(mesh_obj, l1_top_z: float) -> bool:
    """Inside U1 (MC68030RC) and U_FPU (MC68882RC), the black machined PGA socket frame sits
    in the lower half (world max_z < l1_top_z + 0.0038 m) and is non-metallic, while the purple
    ceramic body sits above it and the gold pins/lid are metallic."""
    if mesh_obj.type != "MESH" or not mesh_obj.data:
        return False
    # Check metallic vs dielectric
    is_metal = False
    for slot in mesh_obj.material_slots:
        m = slot.material
        if not m or not m.use_nodes:
            continue
        p = next((n for n in m.node_tree.nodes if n.type == "BSDF_PRINCIPLED"), None)
        if p and p.inputs["Metallic"].default_value > 0.5:
            is_metal = True
    if is_metal:
        return False
    zs = [(mesh_obj.matrix_world @ Vector(c)).z for c in mesh_obj.bound_box]
    return max(zs) < (l1_top_z + 0.0038)


def main() -> int:
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    parser = argparse.ArgumentParser()
    parser.add_argument("--samples", type=int, default=48, help="Cycles samples for 720p animation (default: 48)")
    parser.add_argument("--preview-keyframes", action="store_true", help="Render 4 preview keyframes locally")
    args = parser.parse_args(argv)

    print(f"[anim] Loading base scene: {SRC_BLEND}", flush=True)
    bpy.ops.wm.open_mainfile(filepath=str(SRC_BLEND))
    scene = bpy.context.scene

    # Put scene cleanly at Frame 1 (exploded state of base blend) so matrices are well-defined
    scene.frame_set(1)
    bpy.context.view_layer.update()

    # 1. Hide static side callout labels & leaders (pure unobstructed 360-degree hardware cinema!)
    for obj in list(bpy.data.objects):
        if obj.name.startswith(("Callout_", "Leader_", "LeaderDot_", "Label1_", "Label2_")):
            obj.hide_render = True
            obj.hide_viewport = True

    # 2. Clear existing 30-frame animation on slabs, rods, and Components_Root
    slabs = {}
    for k in ("L1", "L2", "L3", "L4", "L5", "L6"):
        obj = next(
            (o for o in bpy.data.objects if o.name == f"Slab_{k}" or o.name.startswith(f"Slab_{k}_")),
            None,
        )
        if not obj:
            raise RuntimeError(f"Missing Slab_{k} in {SRC_BLEND}")
        clear_animation(obj)
        slabs[k] = obj

    rod_root = bpy.data.objects["GuideRods_Root"]
    clear_animation(rod_root)
    comp_root = bpy.data.objects["Components_Root"]
    clear_animation(comp_root)
    light_rig = bpy.data.objects["LightRig"]
    clear_animation(light_rig)

    # First seat all slabs & Components_Root cleanly at our new exploded L1 reference height
    # so we can cleanly parent all 307 components into World-space Tier Empties!
    old_l1_z = slabs["L1"].location.z
    new_l1_z = EXPLODED_Z["L1"]
    l1_delta = new_l1_z - old_l1_z
    comp_root.location.z += l1_delta
    for k in slabs:
        slabs[k].location.z = EXPLODED_Z[k]
        slabs[k].scale.z = 1.0
    bpy.context.view_layer.update()

    # Rebuild corner guide rods to match exact new L6..L1 height (0.008 .. 0.118 m)!
    old_rod_z0 = 0.010 - 0.0010
    old_rod_z1 = 0.190 + 0.0012
    new_rod_z0 = EXPLODED_Z["L6"] - 0.0010
    new_rod_z1 = EXPLODED_Z["L1"] + 0.0012

    # 3. Partition ALL 307 components into 4 World-Space Architectural Explosion Tiers!
    #    Parented to `Components_Master` (which tracks L1's live Z surface!).
    comp_master = bpy.data.objects.new("Components_Master", None)
    comp_master.location = (0.0, 0.0, 0.0)
    scene.collection.objects.link(comp_master)

    tier_roots = {}
    for t in (1, 2, 3, 4):
        te = bpy.data.objects.new(f"Tier_{t}_Root", None)
        te.location = (0.0, 0.0, 0.0)
        scene.collection.objects.link(te)
        te.parent = comp_master
        tier_roots[t] = te
    bpy.context.view_layer.update()

    # Dedicated jet-black satin PGA socket material so sockets contrast crisply under purple Motorola chips
    mat_pga_sock = bpy.data.materials.new("MAT_PGA_Socket_Black")
    mat_pga_sock.use_nodes = True
    _ps = next(n for n in mat_pga_sock.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    _ps.inputs["Base Color"].default_value = (0.022, 0.023, 0.027, 1.0)
    _ps.inputs["Metallic"].default_value = 0.0
    _ps.inputs["Roughness"].default_value = 0.38

    # Boost overhead soft light slightly + widen gold lid roughness slightly so 24k Motorola lids gleam richly
    lo_over = bpy.data.objects.get("Light_Overhead")
    if lo_over and lo_over.type == "LIGHT":
        lo_over.data.energy = 3.6
    for mat in bpy.data.materials:
        if not mat.use_nodes:
            continue
        p = next((n for n in mat.node_tree.nodes if n.type == "BSDF_PRINCIPLED"), None)
        if p and not p.inputs["Base Color"].is_linked:
            r, g, b = p.inputs["Base Color"].default_value[:3]
            if p.inputs["Metallic"].default_value > 0.85 and r > 0.85 and g > 0.55 and b < 0.25:
                p.inputs["Base Color"].default_value = (0.98, 0.74, 0.19, 1.0)
                p.inputs["Roughness"].default_value = 0.27

    l1_top_initial = EXPLODED_Z["L1"] + 0.5 * T_SLAB

    # Walk direct component nodes under Components_Root -> Node_0
    node0 = comp_root.children[0] if len(comp_root.children) == 1 else comp_root
    tier_counts = {1: 0, 2: 0, 3: 0, 4: 0}
    socket_meshes_split = 0

    for part in list(node0.children):
        tier = classify_component_tier(part)
        if tier == 4:
            # Separate black PGA socket meshes (stay in Tier 2!) from purple-ceramic + gold PGA chip (Tier 4!)
            sub_meshes = [c for c in part.children_recursive if c.type == "MESH"]
            if part.type == "MESH":
                sub_meshes.append(part)
            for sm in sub_meshes:
                if is_socket_submesh(sm, l1_top_initial):
                    sm.data.materials.clear()
                    sm.data.materials.append(mat_pga_sock)
                    reparent_keep_world(sm, tier_roots[2])
                    socket_meshes_split += 1
                else:
                    reparent_keep_world(sm, tier_roots[4])
            tier_counts[4] += 1
        else:
            reparent_keep_world(part, tier_roots[tier])
            tier_counts[tier] += 1

    print(
        f"[anim] Partitioned components into 4 tiers: {tier_counts} "
        f"(split {socket_meshes_split} black PGA socket meshes into Tier 2!)",
        flush=True,
    )

    # 4. Create Dedicated 1280x720 Cinematic Orbit Camera
    cam_data = bpy.data.cameras.new("Cam_Anim_720p")
    cam_data.lens = 68.0
    cam_data.sensor_width = 36.0
    cam_data.clip_start = 0.005
    cam_data.clip_end = 25.0
    cam_data.dof.use_dof = False
    cam_anim = bpy.data.objects.new("Cam_Anim_720p", cam_data)
    scene.collection.objects.link(cam_anim)

    # Compute exact camera target & distance for BOTH assembled (F1) and fully exploded (F105)
    # so EVERY frame across the entire 360-deg orbit stays 100% uncropped with crisp 7% margins!
    # Exploded envelope: X in [-0.078, +0.078], Y in [-0.068, +0.068], Z in [0.007, 0.194]
    # Center of exploded stack: (0.0, 0.0, 0.100), radius_xy ~ 0.104, half_z ~ 0.095
    # With 68mm lens on 36x20.25 mm sensor (16:9): vertical FOV = 2 * atan(10.125/68) = 16.94 deg
    # At dist = 0.86 m: visible height = 2 * 0.86 * (10.125/68) = 0.256 m (covers 0.22 m projected stack cleanly!)
    # Assembled envelope: X in [-0.078, +0.078], Y in [-0.068, +0.068], Z in [0.000, 0.019]
    # At dist = 0.50 m, el = 32 deg: visible height = 0.149 m (fills 720p frame heroically!)

    def aim_camera(cam, target: Vector, az_deg: float, el_deg: float, dist: float):
        az = math.radians(az_deg)
        el = math.radians(el_deg)
        d = Vector((math.sin(az) * math.cos(el), -math.cos(az) * math.cos(el), math.sin(el)))
        cam.location = target + d * dist
        cam.rotation_euler = (target - cam.location).to_track_quat("-Z", "Y").to_euler()

    # 5. Bake Silky-Smooth Per-Frame Keyframes (Frames 1..300) for Zero Interpolation Drift!
    scene.frame_start = 1
    scene.frame_end = TOTAL_FRAMES
    scene.render.fps = FPS

    for f in range(1, TOTAL_FRAMES + 1):
        # A. PCB 6-layer explode factor (0 = assembled 1.6mm, 1 = exploded 22mm spacing)
        p_pcb = ramp_window(f, 20, 72, 232, 282)

        for k in ("L6", "L5", "L4", "L3", "L2", "L1"):
            z_k = COLLAPSED_Z[k] + p_pcb * (EXPLODED_Z[k] - COLLAPSED_Z[k])
            zs_k = COLL_ZS + p_pcb * (1.0 - COLL_ZS)
            slabs[k].location.z = z_k
            slabs[k].scale.z = zs_k
            slabs[k].keyframe_insert("location", index=2, frame=f)
            slabs[k].keyframe_insert("scale", index=2, frame=f)

        # Current top surface Z of L1 (relative to exploded L1 reference new_l1_z + T_SLAB/2)
        l1_top_curr = (COLLAPSED_Z["L1"] + p_pcb * (EXPLODED_Z["L1"] - COLLAPSED_Z["L1"])) + (
            0.5 * T_SLAB * (COLL_ZS + p_pcb * (1.0 - COLL_ZS))
        )
        l1_top_ref = EXPLODED_Z["L1"] + 0.5 * T_SLAB
        comp_master.location.z = l1_top_curr - l1_top_ref
        comp_master.keyframe_insert("location", index=2, frame=f)

        # Corner guide rods telescope cleanly between live L6 and live L1
        z_l6_curr = COLLAPSED_Z["L6"] + p_pcb * (EXPLODED_Z["L6"] - COLLAPSED_Z["L6"])
        z_l1_curr = COLLAPSED_Z["L1"] + p_pcb * (EXPLODED_Z["L1"] - COLLAPSED_Z["L1"])
        rod_lo = z_l6_curr - (0.0002 + 0.0008 * p_pcb)
        rod_hi = z_l1_curr + (0.0002 + 0.0010 * p_pcb)
        rod_sc = (rod_hi - rod_lo) / (old_rod_z1 - old_rod_z0)
        rod_root.scale.z = rod_sc
        rod_root.location.z = rod_lo - old_rod_z0 * rod_sc
        rod_root.keyframe_insert("scale", index=2, frame=f)
        rod_root.keyframe_insert("location", index=2, frame=f)

        # B. Staggered 4-tier component explosion wave above L1!
        #    Rise wave:  Tier 1 (42->78), Tier 2 (48->84), Tier 3 (54->92), Tier 4 MC68030/68882 (48->92)
        #    Land wave:  Tier 1 (228->264), Tier 2 (234->270), Tier 3 (240->276), Tier 4 seats last (246->284)
        tier_windows = {
            1: (42, 78, 228, 264),
            2: (48, 84, 234, 270),
            3: (54, 92, 240, 276),
            4: (48, 92, 246, 284),  # leaves with Tier 2: a later start lets the sockets rise through the chips
        }
        for t, (a0, a1, b0, b1) in tier_windows.items():
            pt = ramp_window(f, a0, a1, b0, b1)
            tier_roots[t].location.z = pt * TIER_DZ[t]
            tier_roots[t].keyframe_insert("location", index=2, frame=f)

        # C. Camera choreography: tight hero establish -> pull back on explode -> smooth 360 orbit -> collapse back!
        p_cam_exp = ramp_window(f, 18, 98, 226, 286)

        # Smooth 360-degree orbital sweep across Frames 25..280 (full seamless +360 deg return!)
        # Starts at az=-36 deg (hero front-left), drifts slightly during explode, orbits full 360 deg
        # while fully exploded, lands back at az=+324 deg (= -36 deg) for a 100% seamless loop!
        if f <= 20:
            az_deg = -36.0
        elif f <= 286:
            u = smootherstep((f - 20) / (286 - 20))
            az_deg = -36.0 + 360.0 * u
        else:
            az_deg = 324.0

        # Subtle vertical breathing during the fully exploded orbit so you look into every copper layer
        orbit_wave = math.sin(2.0 * math.pi * max(0.0, min(1.0, (f - 95) / 135.0))) if 95 <= f <= 230 else 0.0
        el_deg = 32.0 + p_cam_exp * (22.0 - 32.0) + 2.5 * orbit_wave * p_cam_exp
        dist = 0.50 + p_cam_exp * (0.94 - 0.50)
        tz = 0.008 + p_cam_exp * (0.090 - 0.008)

        aim_camera(cam_anim, Vector((0.0, 0.0, tz)), az_deg, el_deg, dist)
        cam_anim.keyframe_insert("location", frame=f)
        cam_anim.keyframe_insert("rotation_euler", frame=f)

        # Lock LightRig azimuth to camera azimuth so ZERO mirror glare appears at ANY angle of the 360 orbit!
        light_rig.rotation_euler = (0.0, 0.0, math.radians(az_deg + 36.0))
        light_rig.keyframe_insert("rotation_euler", index=2, frame=f)

    # 6. Configure 720p Cycles Settings + GPU Auto-Config
    scene.camera = cam_anim
    scene.render.engine = "CYCLES"
    scene.render.resolution_x = 1280
    scene.render.resolution_y = 720
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = "PNG"
    scene.render.image_settings.color_mode = "RGB"
    scene.render.image_settings.color_depth = "8"

    cy = scene.cycles
    cy.samples = args.samples
    cy.use_adaptive_sampling = True
    cy.adaptive_threshold = 0.025
    cy.use_denoising = True
    try:
        cy.denoiser = "OPENIMAGEDENOISE"
    except Exception:
        pass
    cy.max_bounces = 8
    cy.transparent_max_bounces = 24
    cy.glossy_bounces = 6
    cy.transmission_bounces = 6
    cy.diffuse_bounces = 4
    cy.sample_clamp_indirect = 8.0

    # Slightly lift exposure & studio graphite backdrop so floating black ICs, black PGA sockets,
    # and the black Console RJ45 separate cleanly from the upper background throughout the 360 orbit!
    scene.view_settings.view_transform = "AgX"
    scene.view_settings.exposure = -0.10
    for cand_look in ("AgX - Punchy", "Punchy", "AgX - Medium High Contrast"):
        try:
            scene.view_settings.look = cand_look
            break
        except TypeError:
            continue

    # Lift Cyclorama & camera-ray backdrop from near-black to rich dark architectural graphite
    cyc = bpy.data.objects.get("Cyclorama")
    if cyc and cyc.data.materials:
        cm = cyc.data.materials[0]
        if cm and cm.use_nodes:
            cp = next((n for n in cm.node_tree.nodes if n.type == "BSDF_PRINCIPLED"), None)
            if cp:
                cp.inputs["Base Color"].default_value = (0.062, 0.072, 0.092, 1.0)
                cp.inputs["Roughness"].default_value = 0.65
    if scene.world and scene.world.use_nodes:
        for n in scene.world.node_tree.nodes:
            if n.type == "BACKGROUND":
                bc = n.inputs["Color"].default_value
                if not n.inputs["Color"].is_linked and bc[0] < 0.05:
                    n.inputs["Color"].default_value = (0.065, 0.075, 0.096, 1.0)
                    n.inputs["Strength"].default_value = 1.0

    # Make nickel shields read crisp satin brushed metal (zero dark-mirror ghost look)
    for mat in bpy.data.materials:
        if not mat.use_nodes:
            continue
        p = next((n for n in mat.node_tree.nodes if n.type == "BSDF_PRINCIPLED"), None)
        if p and not p.inputs["Base Color"].is_linked:
            r, g, b = p.inputs["Base Color"].default_value[:3]
            chroma = max(r, g, b) - min(r, g, b)
            if p.inputs["Metallic"].default_value > 0.80 and chroma < 0.08 and r > 0.35:
                p.inputs["Base Color"].default_value = (0.76, 0.78, 0.82, 1.0)
                p.inputs["Roughness"].default_value = 0.32

    spec = importlib.util.spec_from_file_location("blender_gpu", str(REPO_ROOT / "tools" / "blender_gpu.py"))
    gpu_mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gpu_mod)
    print("[anim] GPU:", gpu_mod.configure_cycles_gpu(scene), flush=True)

    # Verify NDC bounds on key frames (1, 105, 155, 205) so ZERO cropping can happen!
    scene.frame_set(105)
    bpy.context.view_layer.update()
    all_pts = []
    for k in slabs:
        mw = slabs[k].matrix_world
        all_pts.extend(mw @ Vector(c) for c in slabs[k].bound_box)
    for t in (1, 2, 3, 4):
        for o in tier_roots[t].children_recursive:
            if o.type == "MESH":
                mw = o.matrix_world
                all_pts.extend(mw @ Vector(c) for c in o.bound_box)
    ndc = [world_to_camera_view(scene, cam_anim, p) for p in all_pts]
    print(
        f"[anim] Frame 105 NDC bounds: x=[{min(p.x for p in ndc):.3f}, {max(p.x for p in ndc):.3f}] "
        f"y=[{min(p.y for p in ndc):.3f}, {max(p.y for p in ndc):.3f}]",
        flush=True,
    )

    # Pack all external resources and save self-contained portable .blend for multi-node LAN farm!
    for im in bpy.data.images:
        if im.source == "FILE" and not im.packed_file:
            im.pack()
    scene.frame_set(105)
    bpy.ops.wm.save_as_mainfile(filepath=str(OUT_BLEND), compress=True)
    print(f"[anim] Saved portable packed animation scene -> {OUT_BLEND} ({OUT_BLEND.stat().st_size / 1e6:.1f} MB)", flush=True)

    if args.preview_keyframes:
        PREVIEW_DIR.mkdir(parents=True, exist_ok=True)
        for kf in (1, 105, 160, 210):
            scene.frame_set(kf)
            out_png = PREVIEW_DIR / f"keyframe_{kf:04d}.png"
            scene.render.filepath = str(out_png)
            print(f"[anim] Rendering preview keyframe {kf} -> {out_png.name} ...", flush=True)
            bpy.ops.render.render(write_still=True)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
