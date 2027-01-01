#!/usr/bin/env python3
"""
JES-68K & JES-DG64 — Photorealistic Blender 5.2 LTS Studio Scene Builder
================================================================================
Exports full-detail 3D GLB assemblies from KiCad 10 (with socketed MC68030RC,
MC68882RC, and RP2350B seated in place on temporary render copies so production
.kicad_pcb files stay 100% untouched), combines them with the Frog Design
"Snow White" OpenSCAD enclosures, adds a procedural 64-pin EDAC Genesis
cartridge edge connector on JES-DG64, upgrades Cycles PBR materials, sets up a
3-point studio lighting + seamless cyclorama rig with 4 cameras and an
Assembled (Frame 1) <-> Exploded (Frame 30) animation, saves:

    blender/jes68k_studio.blend

and renders Cycles Metal GPU studio previews to:

    blender/renders/jes68k_blender_pcb_iso.png
    blender/renders/jes68k_blender_rear_iso.png
    blender/renders/jes68k_blender_exploded.png
    blender/renders/jes68k_blender_assembled.png

Usage:
    python3 blender/build_blender_scene.py                 # build .blend + render all views
    python3 blender/build_blender_scene.py --no-render     # build .blend only
    python3 blender/build_blender_scene.py --force-glb     # force re-export of KiCad GLBs
    python3 blender/build_blender_scene.py --samples 192   # higher Cycles sample count
"""

import argparse
import math
import os
import subprocess
import sys
import tempfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(SCRIPT_DIR)
ASSETS_DIR = os.path.join(SCRIPT_DIR, "assets")
RENDERS_DIR = os.path.join(SCRIPT_DIR, "renders")
STL_DIR = os.path.join(REPO_ROOT, "enclosures", "stl")
MODELS3D_DIR = os.path.join(REPO_ROOT, "hardware", "models3d")

BLENDER_BIN = "/Applications/Blender.app/Contents/MacOS/Blender"
KICAD_CLI = "/opt/homebrew/bin/kicad-cli"

JES68K_PCB = os.path.join(REPO_ROOT, "hardware", "jes68k_rev01.kicad_pcb")
DG64_PCB = os.path.join(REPO_ROOT, "hardware", "cart_dock_genesis", "jes_dg64_cart_dock.kicad_pcb")

JES68K_GLB = os.path.join(ASSETS_DIR, "jes68k_rev01.glb")
DG64_GLB = os.path.join(ASSETS_DIR, "jes_dg64_cart_dock.glb")
BLEND_OUT = os.path.join(SCRIPT_DIR, "jes68k_studio.blend")

# Exact mechanical constants (in meters) matching enclosures/*.scad and KiCad GLB exports
# JES-68K Console: PCB 150.0 x 128.0 x 1.6 mm (KiCad X=[25,175], Y=[40,168] -> GLB Y=[-168,-40])
#                 Case 160.0 x 134.6 x 38.0 mm (OX=5.0 mm, OY=3.3 mm, PCB_Z=7.0 mm)
JES68K_CASE_W = 0.1600
JES68K_CASE_D = 0.1346
JES68K_CASE_H = 0.0380
JES68K_PCB_CX_GLB = 0.1000   # (0.025 + 0.175) / 2
JES68K_PCB_CY_GLB = -0.1040  # (-0.168 + -0.040) / 2
JES68K_PCB_Z = 0.0070

# JES-DG64 Cart Dock: PCB 118.0 x 68.0 x 1.6 mm (KiCad X=[40,158], Y=[50,118] -> GLB Y=[-118,-50])
#                     Case 130.8 x 74.6 x 31.0 mm (OX=6.4 mm, OY=3.3 mm, PCB_Z=6.6 mm)
DG64_CASE_W = 0.1308
DG64_CASE_D = 0.0746
DG64_CASE_H = 0.0310
DG64_PCB_CX_GLB = 0.0990    # (0.040 + 0.158) / 2
DG64_PCB_CY_GLB = -0.0840   # (-0.118 + -0.050) / 2
DG64_PCB_Z = 0.0066

# World placement of JES-DG64 beside JES-68K for dual-system studio shots
DG64_WORLD_POS = (0.178, -0.018, 0.0)
DG64_WORLD_ROT_Z_DEG = -12.0


# =============================================================================
# PART 1: HOST DRIVER (KiCad 10 GLB export -> invokes Blender 5.2 headless)
# =============================================================================

def needs_glb_export(pcb_path: str, glb_path: str, force: bool) -> bool:
    if force or not os.path.exists(glb_path):
        return True
    return os.path.getmtime(pcb_path) > os.path.getmtime(glb_path)


def export_kicad_glb(pcb_path: str, glb_path: str, is_dg64: bool = False):
    os.makedirs(os.path.dirname(glb_path), exist_ok=True)
    prj_dir = os.path.dirname(pcb_path)
    with tempfile.TemporaryDirectory(prefix="jes68k_glb_") as tdir:
        tmp_pcb = os.path.join(tdir, os.path.basename(pcb_path))
        with open(pcb_path, "r", encoding="utf-8") as f:
            raw = f.read()

        # Render-only patch: display socketed DNP TH chips (MC68030RC U1 & MC68882RC U_FPU) seated in sockets
        raw = raw.replace("(attr dnp)", "(attr through_hole)")
        raw = raw.replace("(attr through_hole dnp)", "(attr through_hole)")

        # Render-only patch for JES-DG64 U4 (RP2350B QFN-80): map missing stock .step to custom RP2350B WRL
        if is_dg64:
            rp_wrl = os.path.join(MODELS3D_DIR, "RP2350B_QFN80.wrl")
            if os.path.exists(rp_wrl):
                raw = raw.replace(
                    "${KICAD10_3DMODEL_DIR}/Package_DFN_QFN.3dshapes/QFN-80-1EP_10x10mm_P0.4mm_EP3.4x3.4mm.step",
                    rp_wrl,
                )

        with open(tmp_pcb, "w", encoding="utf-8") as f:
            f.write(raw)

        cmd = [
            KICAD_CLI, "pcb", "export", "glb",
            "--define-var", f"KIPRJMOD={prj_dir}",
            "--include-tracks",
            "--include-pads",
            "--include-zones",
            "--include-silkscreen",
            "--include-soldermask",
            "--user-origin", "0x0mm",  # sheet coordinates: the board files' grid origin is their lower-left corner
            "-o", glb_path,
            tmp_pcb,
        ]
        print(f"  [KiCad GLB] Exporting {os.path.basename(glb_path)} ...")
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode != 0:
            sys.stderr.write(res.stdout + "\n" + res.stderr + "\n")
            raise RuntimeError(f"kicad-cli failed exporting {glb_path}")
        if res.stderr.strip():
            for line in res.stderr.strip().splitlines():
                print(f"    kicad-cli: {line}")
        size_mb = os.path.getsize(glb_path) / (1024 * 1024)
        print(f"  [KiCad GLB] OK -> {glb_path} ({size_mb:.1f} MB)")


def ensure_stls_exist():
    required = [
        "jes68k_console_bottom.stl", "jes68k_console_top.stl",
        "jes68k_console_trim.stl", "jes68k_console_lightpipes.stl", "jes68k_console_buttons.stl",
        "jes_dg64_dock_bottom.stl", "jes_dg64_dock_top.stl",
        "jes_dg64_dock_trim.stl", "jes_dg64_dock_lightpipes.stl", "jes_dg64_dock_buttons.stl",
    ]
    missing = [f for f in required if not os.path.exists(os.path.join(STL_DIR, f))]
    if missing:
        print(f"  [OpenSCAD] Generating missing enclosure STLs ({len(missing)} files) ...")
        subprocess.run([sys.executable, os.path.join(REPO_ROOT, "enclosures", "build_enclosures.py")], check=True)


def run_host_driver():
    parser = argparse.ArgumentParser(description="Build JES-68K & JES-DG64 Blender studio scene and renders.")
    parser.add_argument("--force-glb", action="store_true", help="Force re-export of KiCad 10 GLB files")
    parser.add_argument("--no-render", action="store_true", help="Skip Cycles PNG preview renders")
    parser.add_argument("--samples", type=int, default=128, help="Cycles samples per pixel (default: 128)")
    parser.add_argument("--width", type=int, default=1800, help="Render width in pixels (default: 1800)")
    parser.add_argument("--height", type=int, default=1200, help="Render height in pixels (default: 1200)")
    parser.add_argument("--views", nargs="*", default=["pcb_iso", "rear_iso", "exploded", "assembled"],
                        help="Subset of views to render (pcb_iso, rear_iso, exploded, assembled)")
    args = parser.parse_args()

    if not os.path.exists(BLENDER_BIN):
        raise FileNotFoundError(f"Blender not found at {BLENDER_BIN}")

    ensure_stls_exist()

    if needs_glb_export(JES68K_PCB, JES68K_GLB, args.force_glb):
        export_kicad_glb(JES68K_PCB, JES68K_GLB, is_dg64=False)
    else:
        print(f"  [KiCad GLB] Up-to-date: {JES68K_GLB} ({os.path.getsize(JES68K_GLB)/(1024*1024):.1f} MB)")

    if needs_glb_export(DG64_PCB, DG64_GLB, args.force_glb):
        export_kicad_glb(DG64_PCB, DG64_GLB, is_dg64=True)
    else:
        print(f"  [KiCad GLB] Up-to-date: {DG64_GLB} ({os.path.getsize(DG64_GLB)/(1024*1024):.1f} MB)")

    os.makedirs(RENDERS_DIR, exist_ok=True)

    blender_cmd = [
        BLENDER_BIN,
        "--background",
        "--python", os.path.abspath(__file__),
        "--",
        "--inside-blender",
        "--samples", str(args.samples),
        "--width", str(args.width),
        "--height", str(args.height),
    ]
    if args.no_render:
        blender_cmd.append("--no-render")
    if args.views:
        blender_cmd.extend(["--views", *args.views])

    print(f"  [Blender] Launching Blender 5.2 LTS headless build ...")
    subprocess.run(blender_cmd, check=True)


# =============================================================================
# PART 2: BLENDER SCENE BUILDER (runs inside Blender 5.2 LTS Python)
# =============================================================================

def run_inside_blender():
    import bpy
    import bmesh
    import mathutils

    # Parse args after "--"
    argv = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    parser = argparse.ArgumentParser()
    parser.add_argument("--inside-blender", action="store_true")
    parser.add_argument("--no-render", action="store_true")
    parser.add_argument("--samples", type=int, default=128)
    parser.add_argument("--width", type=int, default=1800)
    parser.add_argument("--height", type=int, default=1200)
    parser.add_argument("--views", nargs="*", default=["case_hero", "assembled", "exploded", "case_rear", "pcb_iso", "rear_iso"])
    args = parser.parse_args(argv)

    # Start completely clean
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.unit_settings.system = "METRIC"
    scene.unit_settings.scale_length = 1.0
    scene.frame_start = 1
    scene.frame_end = 30
    scene.render.fps = 30

    # Configure Cycles on Apple Metal GPU + OpenImageDenoise + AgX
    scene.render.engine = "CYCLES"
    prefs = bpy.context.preferences.addons["cycles"].preferences
    prefs.compute_device_type = "METAL"
    prefs.get_devices()
    gpu_found = False
    for dev in prefs.devices:
        if dev.type == "METAL":
            dev.use = True
            gpu_found = True
            print(f"  [Cycles] Enabled Metal GPU: {dev.name}")
        else:
            dev.use = False
    scene.cycles.device = "GPU" if gpu_found else "CPU"
    scene.cycles.samples = args.samples
    scene.cycles.use_adaptive_sampling = True
    scene.cycles.adaptive_threshold = 0.015
    scene.cycles.use_denoising = True
    scene.cycles.denoiser = "OPENIMAGEDENOISE"
    scene.cycles.max_bounces = 8
    scene.cycles.diffuse_bounces = 4
    scene.cycles.glossy_bounces = 4
    scene.cycles.transmission_bounces = 6
    scene.cycles.transparent_max_bounces = 6
    scene.cycles.sample_clamp_indirect = 8.0

    scene.render.resolution_x = args.width
    scene.render.resolution_y = args.height
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = "PNG"
    scene.render.image_settings.color_mode = "RGB"
    scene.render.image_settings.color_depth = "8"

    # Color management: AgX for natural photographic highlights on gold & Snow White plastic
    scene.view_settings.view_transform = "AgX"
    try:
        scene.view_settings.look = "AgX - Punchy"
    except Exception:
        try:
            scene.view_settings.look = "AgX - Medium High Contrast"
        except Exception:
            scene.view_settings.look = "None"
    scene.view_settings.exposure = -0.15

    # -------------------------------------------------------------------------
    # Collections
    # -------------------------------------------------------------------------
    def make_collection(name: str):
        col = bpy.data.collections.new(name)
        scene.collection.children.link(col)
        return col

    col_jes68k_pcb = make_collection("01_JES68K_Motherboard")
    col_dg64_pcb = make_collection("02_JES_DG64_CartDock")
    col_jes68k_case = make_collection("03_JES68K_SnowWhite_Case")
    col_dg64_case = make_collection("04_JES_DG64_SnowWhite_Case")
    col_studio = make_collection("05_Studio_Rig")

    def move_to_collection(obj, target_col):
        for c in list(obj.users_collection):
            c.objects.unlink(obj)
        target_col.objects.link(obj)

    def make_empty(name: str, col, location=(0.0, 0.0, 0.0), rotation_deg=(0.0, 0.0, 0.0), parent=None):
        emp = bpy.data.objects.new(name, None)
        emp.empty_display_type = "PLAIN_AXES"
        emp.empty_display_size = 0.015
        emp.location = location
        emp.rotation_euler = tuple(math.radians(a) for a in rotation_deg)
        col.objects.link(emp)
        if parent is not None:
            emp.parent = parent
        return emp

    # -------------------------------------------------------------------------
    # Cycles PBR Materials (Frog Design Snow White + Studio + Hardware Accents)
    # -------------------------------------------------------------------------
    def build_snow_white_platinum_mat():
        mat = bpy.data.materials.new("Mat_SnowWhite_Platinum_ABS")
        if not mat.use_nodes:
            mat.use_nodes = True
        nt = mat.node_tree
        nt.nodes.clear()
        out = nt.nodes.new("ShaderNodeOutputMaterial")
        bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
        # 1987 Macintosh IIci Platinum (warm satin alabaster ABS)
        bsdf.inputs["Base Color"].default_value = (0.66, 0.625, 0.565, 1.0)
        bsdf.inputs["Metallic"].default_value = 0.0
        bsdf.inputs["Roughness"].default_value = 0.34
        if "Specular IOR Level" in bsdf.inputs:
            bsdf.inputs["Specular IOR Level"].default_value = 0.45
        if "Coat Weight" in bsdf.inputs:
            bsdf.inputs["Coat Weight"].default_value = 0.10
            bsdf.inputs["Coat Roughness"].default_value = 0.32

        # Subtle micro-bead injection-molded texture bump
        tex_coord = nt.nodes.new("ShaderNodeTexCoord")
        noise = nt.nodes.new("ShaderNodeTexNoise")
        noise.inputs["Scale"].default_value = 900.0
        noise.inputs["Detail"].default_value = 5.0
        noise.inputs["Roughness"].default_value = 0.6
        bump = nt.nodes.new("ShaderNodeBump")
        bump.inputs["Strength"].default_value = 0.025
        bump.inputs["Distance"].default_value = 0.0002

        nt.links.new(tex_coord.outputs["Object"], noise.inputs["Vector"])
        nt.links.new(noise.outputs["Fac"], bump.inputs["Height"])
        nt.links.new(bump.outputs["Normal"], bsdf.inputs["Normal"])
        nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])
        return mat

    def build_charcoal_trim_mat():
        mat = bpy.data.materials.new("Mat_NeXT_Charcoal_Trim")
        if not mat.use_nodes:
            mat.use_nodes = True
        nt = mat.node_tree
        bsdf = nt.nodes.get("Principled BSDF")
        bsdf.inputs["Base Color"].default_value = (0.032, 0.034, 0.040, 1.0)
        bsdf.inputs["Metallic"].default_value = 0.0
        bsdf.inputs["Roughness"].default_value = 0.40
        if "Specular IOR Level" in bsdf.inputs:
            bsdf.inputs["Specular IOR Level"].default_value = 0.45
        return mat

    def build_acrylic_lightpipe_mat():
        mat = bpy.data.materials.new("Mat_Clear_Acrylic_Lightpipe")
        if not mat.use_nodes:
            mat.use_nodes = True
        nt = mat.node_tree
        bsdf = nt.nodes.get("Principled BSDF")
        bsdf.inputs["Base Color"].default_value = (0.94, 0.97, 1.0, 1.0)
        bsdf.inputs["Metallic"].default_value = 0.0
        bsdf.inputs["Roughness"].default_value = 0.06
        bsdf.inputs["IOR"].default_value = 1.49
        if "Transmission Weight" in bsdf.inputs:
            bsdf.inputs["Transmission Weight"].default_value = 0.92
        return mat

    def build_button_mat():
        mat = bpy.data.materials.new("Mat_Tactile_Button_ABS")
        if not mat.use_nodes:
            mat.use_nodes = True
        nt = mat.node_tree
        bsdf = nt.nodes.get("Principled BSDF")
        bsdf.inputs["Base Color"].default_value = (0.14, 0.14, 0.16, 1.0)
        bsdf.inputs["Metallic"].default_value = 0.0
        bsdf.inputs["Roughness"].default_value = 0.36
        return mat

    def build_pbt_black_mat():
        mat = bpy.data.materials.new("Mat_EDAC_CartSlot_PBT")
        if not mat.use_nodes:
            mat.use_nodes = True
        nt = mat.node_tree
        bsdf = nt.nodes.get("Principled BSDF")
        bsdf.inputs["Base Color"].default_value = (0.022, 0.022, 0.026, 1.0)
        bsdf.inputs["Metallic"].default_value = 0.0
        bsdf.inputs["Roughness"].default_value = 0.36
        if "Specular IOR Level" in bsdf.inputs:
            bsdf.inputs["Specular IOR Level"].default_value = 0.48
        return mat

    def build_gold_contact_mat():
        mat = bpy.data.materials.new("Mat_EDAC_Gold_Contact")
        if not mat.use_nodes:
            mat.use_nodes = True
        nt = mat.node_tree
        bsdf = nt.nodes.get("Principled BSDF")
        bsdf.inputs["Base Color"].default_value = (0.94, 0.72, 0.20, 1.0)
        bsdf.inputs["Metallic"].default_value = 0.98
        bsdf.inputs["Roughness"].default_value = 0.18
        return mat

    def build_cyclorama_mat():
        mat = bpy.data.materials.new("Mat_Studio_Cyclorama")
        if not mat.use_nodes:
            mat.use_nodes = True
        nt = mat.node_tree
        bsdf = nt.nodes.get("Principled BSDF")
        # Architectural industrial-design cool-slate sweep (rich contrast for BOTH PCB & Snow White!)
        bsdf.inputs["Base Color"].default_value = (0.20, 0.22, 0.27, 1.0)
        bsdf.inputs["Metallic"].default_value = 0.0
        bsdf.inputs["Roughness"].default_value = 0.58
        if "Specular IOR Level" in bsdf.inputs:
            bsdf.inputs["Specular IOR Level"].default_value = 0.22
        return mat

    def build_simple_mat(name, rgba, roughness=0.35, metallic=0.0):
        mat = bpy.data.materials.new(name)
        if not mat.use_nodes:
            mat.use_nodes = True
        bsdf = mat.node_tree.nodes.get("Principled BSDF")
        bsdf.inputs["Base Color"].default_value = rgba
        bsdf.inputs["Metallic"].default_value = metallic
        bsdf.inputs["Roughness"].default_value = roughness
        return mat

    mat_platinum = build_snow_white_platinum_mat()
    mat_trim = build_charcoal_trim_mat()
    mat_pipe = build_acrylic_lightpipe_mat()
    mat_button = build_button_mat()
    mat_edac_pbt = build_pbt_black_mat()
    mat_edac_gold = build_gold_contact_mat()
    mat_cyc = build_cyclorama_mat()

    # -------------------------------------------------------------------------
    # Material Upgrade Pass for KiCad 10 GLB Imports
    # -------------------------------------------------------------------------
    def enhance_kicad_glb_materials(objs):
        """
        KiCad 10's glTF exporter emits STEP plastics/epoxy with Metallic=1.0, Roughness=1.0
        and flat matte soldermask. Classify imported materials by linear RGB + object context
        and upgrade them to physically accurate Cycles PBR shaders.
        """
        seen = set()
        # Track materials used on specific KiCad PCB layers
        soldermask_mats = set()
        silkscreen_mats = set()
        pad_mats = set()
        copper_mats = set()
        pcb_core_mats = set()
        moto_mats = set()

        for obj in objs:
            if obj.type != "MESH" or not obj.data:
                continue
            dname = obj.data.name.lower()
            for m in obj.data.materials:
                if not m:
                    continue
                if "soldermask" in dname:
                    soldermask_mats.add(m)
                elif "silkscreen" in dname:
                    silkscreen_mats.add(m)
                elif "pad" in dname:
                    pad_mats.add(m)
                elif "copper" in dname or "via" in dname:
                    copper_mats.add(m)
                elif dname.endswith("_pcb") or "_pcb." in dname:
                    pcb_core_mats.add(m)
                if "mc68030" in dname or "mc68882" in dname:
                    moto_mats.add(m)

        for obj in objs:
            if obj.type != "MESH" or not obj.data:
                continue
            for mat in obj.data.materials:
                if not mat or mat in seen or not mat.use_nodes:
                    continue
                seen.add(mat)
                bsdf = next((n for n in mat.node_tree.nodes if n.type == "BSDF_PRINCIPLED"), None)
                if not bsdf:
                    continue

                bc = bsdf.inputs["Base Color"].default_value
                r, g, b = bc[0], bc[1], bc[2]
                met = bsdf.inputs["Metallic"].default_value
                rgh = bsdf.inputs["Roughness"].default_value

                # 1. PCB Soldermask -> authentic deep PCBWay emerald green LPI glossy epoxy
                if mat in soldermask_mats:
                    bsdf.inputs["Base Color"].default_value = (0.015, 0.110, 0.044, 1.0)
                    bsdf.inputs["Metallic"].default_value = 0.0
                    bsdf.inputs["Roughness"].default_value = 0.26
                    if "Specular IOR Level" in bsdf.inputs:
                        bsdf.inputs["Specular IOR Level"].default_value = 0.52
                    if "Coat Weight" in bsdf.inputs:
                        bsdf.inputs["Coat Weight"].default_value = 0.55
                        bsdf.inputs["Coat Roughness"].default_value = 0.14
                    mat.name = f"PCB_Soldermask_{mat.name}"
                    continue

                # 2. Silkscreen -> crisp matte-satin titanium white legend ink
                if mat in silkscreen_mats:
                    bsdf.inputs["Base Color"].default_value = (0.94, 0.94, 0.91, 1.0)
                    bsdf.inputs["Metallic"].default_value = 0.0
                    bsdf.inputs["Roughness"].default_value = 0.42
                    mat.name = f"PCB_Silkscreen_{mat.name}"
                    continue

                # 3. FR-4 Edge Substrate
                if mat in pcb_core_mats:
                    bsdf.inputs["Base Color"].default_value = (0.26, 0.24, 0.11, 1.0)
                    bsdf.inputs["Metallic"].default_value = 0.0
                    bsdf.inputs["Roughness"].default_value = 0.65
                    mat.name = f"PCB_FR4_{mat.name}"
                    continue

                # 4. Exposed ENIG Gold Pads (mounting rings H1..H4, SMD pads, TH annular rings)
                if mat in pad_mats:
                    bsdf.inputs["Base Color"].default_value = (0.94, 0.72, 0.19, 1.0)
                    bsdf.inputs["Metallic"].default_value = 0.98
                    bsdf.inputs["Roughness"].default_value = 0.20
                    mat.name = f"PCB_ENIG_Gold_{mat.name}"
                    continue

                # 4b. Under-mask Copper Traces & Tented Vias
                if mat in copper_mats:
                    bsdf.inputs["Base Color"].default_value = (0.045, 0.185, 0.072, 1.0)
                    bsdf.inputs["Metallic"].default_value = 0.22
                    bsdf.inputs["Roughness"].default_value = 0.28
                    mat.name = f"PCB_CopperTrace_{mat.name}"
                    continue

                # 5. Gold Lids / Gold PGA Pins / Gold Header Pins (warm saturated yellow-gold)
                if r > 0.50 and g > 0.32 and b < 0.22 and (r - b) > 0.32:
                    bsdf.inputs["Base Color"].default_value = (0.96, 0.72, 0.17, 1.0)
                    bsdf.inputs["Metallic"].default_value = 0.96
                    bsdf.inputs["Roughness"].default_value = 0.24
                    if "Anisotropic" in bsdf.inputs:
                        bsdf.inputs["Anisotropic"].default_value = 0.35
                    if "Emission Strength" in bsdf.inputs:
                        bsdf.inputs["Emission Strength"].default_value = 0.0
                    mat.name = f"Gold_Metal_{mat.name}"
                    continue

                # 6. Motorola Sintered Purple-Slate Alumina Ceramic (MC68030RC / MC68882RC)
                if mat in moto_mats and b > r and b > g and 0.06 <= b <= 0.35:
                    bsdf.inputs["Base Color"].default_value = (0.105, 0.095, 0.150, 1.0)
                    bsdf.inputs["Metallic"].default_value = 0.0
                    bsdf.inputs["Roughness"].default_value = 0.50
                    if "Specular IOR Level" in bsdf.inputs:
                        bsdf.inputs["Specular IOR Level"].default_value = 0.30
                    mat.name = f"Motorola_Ceramic_{mat.name}"
                    continue

                # 7. RJ45 Status LEDs (Green & Amber)
                if g > 0.35 and r < 0.15 and b < 0.15:
                    bsdf.inputs["Base Color"].default_value = (0.08, 0.72, 0.16, 1.0)
                    bsdf.inputs["Metallic"].default_value = 0.0
                    bsdf.inputs["Roughness"].default_value = 0.18
                    if "Emission Color" in bsdf.inputs:
                        bsdf.inputs["Emission Color"].default_value = (0.12, 0.85, 0.22, 1.0)
                        bsdf.inputs["Emission Strength"].default_value = 0.45
                    continue
                if r > 0.60 and 0.25 < g < 0.60 and b < 0.05 and mat not in moto_mats:
                    bsdf.inputs["Base Color"].default_value = (0.95, 0.55, 0.05, 1.0)
                    bsdf.inputs["Metallic"].default_value = 0.0
                    bsdf.inputs["Roughness"].default_value = 0.18
                    if "Emission Color" in bsdf.inputs:
                        bsdf.inputs["Emission Color"].default_value = (1.0, 0.62, 0.08, 1.0)
                        bsdf.inputs["Emission Strength"].default_value = 0.40
                    continue

                # 7b. Cisco RJ45 Console Blue Stripe (Amphenol 54602)
                if b > 0.35 and g > 0.18 and r < 0.10:
                    bsdf.inputs["Base Color"].default_value = (0.05, 0.36, 0.68, 1.0)
                    bsdf.inputs["Metallic"].default_value = 0.0
                    bsdf.inputs["Roughness"].default_value = 0.30
                    if "Emission Color" in bsdf.inputs:
                        bsdf.inputs["Emission Color"].default_value = (0.08, 0.48, 0.85, 1.0)
                        bsdf.inputs["Emission Strength"].default_value = 0.16
                    continue

                # 8. Fix KiCad STEP glTF bug: dark black epoxy/plastics exported as Metallic=1, Roughness=1
                lum = 0.2126 * r + 0.7152 * g + 0.0722 * b
                chroma = max(r, g, b) - min(r, g, b)

                if lum < 0.14:
                    # IC Epoxy, black headers, PBT connectors, black switches, dark cavities
                    bsdf.inputs["Metallic"].default_value = 0.0
                    bsdf.inputs["Roughness"].default_value = 0.38 if lum > 0.015 else 0.72
                    if "Specular IOR Level" in bsdf.inputs:
                        bsdf.inputs["Specular IOR Level"].default_value = 0.42
                    # Lift crushed pure-black IC packages slightly so chamfer edges catch key light
                    if 0.004 < lum < 0.025:
                        bsdf.inputs["Base Color"].default_value = (0.028, 0.029, 0.032, 1.0)
                elif chroma < 0.08 and lum >= 0.35:
                    # Brushed Stainless / Nickel Connector Shields, SMD Tin Endcaps, IC Leads
                    bsdf.inputs["Metallic"].default_value = 0.90
                    bsdf.inputs["Roughness"].default_value = 0.29
                    bsdf.inputs["Base Color"].default_value = (
                        min(0.88, r * 1.02),
                        min(0.88, g * 1.02),
                        min(0.90, b * 1.04),
                        1.0,
                    )
                elif chroma >= 0.08 and met > 0.8 and rgh > 0.85:
                    # Colored SMD capacitors (tan MLCCs), brown resistors, etc.
                    bsdf.inputs["Metallic"].default_value = 0.0
                    bsdf.inputs["Roughness"].default_value = 0.34
                    if "Coat Weight" in bsdf.inputs:
                        bsdf.inputs["Coat Weight"].default_value = 0.25

    # -------------------------------------------------------------------------
    # Import Helper: KiCad 10 GLB -> Clean Named Hierarchy under Root Empty
    # -------------------------------------------------------------------------
    def import_kicad_glb(filepath: str, root_empty, target_col, prefix: str, offset_xyz):
        before = set(bpy.data.objects)
        bpy.ops.import_scene.gltf(filepath=filepath)
        imported = [o for o in bpy.data.objects if o not in before]

        # Parent top-level imported roots to an inner offset empty so root_empty sits at clean PCB center!
        offset_emp = make_empty(f"{prefix}_GLB_Align", target_col, location=offset_xyz, parent=root_empty)

        for obj in imported:
            move_to_collection(obj, target_col)
            if obj.parent is None:
                obj.parent = offset_emp
            # Replace cryptic KiCad "=>[0:1:1:36]" names with clean readable component names
            if obj.type == "MESH" and obj.data and obj.name.startswith("=>"):
                clean = obj.data.name
                obj.name = f"{prefix}_{clean}"

        enhance_kicad_glb_materials(imported)
        return imported

    # -------------------------------------------------------------------------
    # Import Helper: OpenSCAD STL (mm -> m) -> Aligned under Case Root Empty
    # -------------------------------------------------------------------------
    def import_case_stl(filepath: str, name: str, target_col, parent_empty, offset_xyz, material, rotation_deg=(0.0, 0.0, 0.0)):
        before = set(bpy.data.objects)
        bpy.ops.wm.stl_import(filepath=filepath, global_scale=0.001)
        imported = [o for o in bpy.data.objects if o not in before]
        assert len(imported) == 1, f"Expected 1 object from {filepath}, got {len(imported)}"
        obj = imported[0]
        obj.name = name
        move_to_collection(obj, target_col)
        obj.parent = parent_empty
        obj.location = offset_xyz
        obj.rotation_euler = tuple(math.radians(a) for a in rotation_deg)
        obj.data.materials.clear()
        obj.data.materials.append(material)

        # Preserve crisp architectural Frog Design edges while smoothing cylindrical bosses/fillets
        bpy.context.view_layer.objects.active = obj
        obj.select_set(True)
        try:
            bpy.ops.object.shade_auto_smooth(angle=math.radians(32.0))
        except Exception:
            for poly in obj.data.polygons:
                poly.use_smooth = True
            mod = obj.modifiers.new("EdgeSplit", "EDGE_SPLIT")
            mod.split_angle = math.radians(32.0)
        obj.select_set(False)
        return obj

    def build_front_heritage_badge(parent_empty, target_col):
        """
        Apple x Sun x Sega 6-stripe heritage emblem + charcoal nameplate seated in the
        JES-68K front badge pocket: x_case=[14.3, 39.7], y_case=-0.15, z_case=[19.5, 24.3] mm.
        """
        badge_root = make_empty("JES68K_Front_Heritage_Badge", target_col, location=(0.0, 0.0, 0.0), parent=parent_empty)
        x0 = 0.0143 - JES68K_CASE_W * 0.5
        y_face = -JES68K_CASE_D * 0.5 - 0.00025
        z0 = 0.0195
        bw = 0.0254
        bh = 0.0048
        bd = 0.0008

        # Charcoal brushed aluminum faceplate backing
        plate_mesh = bpy.data.meshes.new("JES68K_Badge_Plate")
        bm = bmesh.new()
        bmesh.ops.create_cube(
            bm, size=1.0,
            matrix=mathutils.Matrix.Translation((x0 + bw * 0.5, y_face + 0.0002, z0 + bh * 0.5))
            @ mathutils.Matrix.Diagonal((bw, bd, bh, 1.0))
        )
        bm.to_mesh(plate_mesh)
        bm.free()
        plate = bpy.data.objects.new("JES68K_Badge_Plate", plate_mesh)
        plate.data.materials.append(build_simple_mat("Mat_Badge_Anodized", (0.04, 0.042, 0.048, 1.0), roughness=0.28, metallic=0.75))
        target_col.objects.link(plate)
        plate.parent = badge_root

        # 6-stripe retro heritage emblem (Green -> Yellow -> Orange -> Red -> Purple -> Sega Cobalt)
        stripe_colors = [
            ("Green",  (0.12, 0.52, 0.14, 1.0)),
            ("Yellow", (0.85, 0.62, 0.04, 1.0)),
            ("Orange", (0.86, 0.28, 0.03, 1.0)),
            ("Red",    (0.72, 0.06, 0.10, 1.0)),
            ("Purple", (0.34, 0.10, 0.54, 1.0)),
            ("Blue",   (0.04, 0.28, 0.78, 1.0)),
        ]
        sw = 0.0036
        sh = (bh - 0.0008) / 6.0
        sx = x0 + 0.0014 + sw * 0.5
        for idx, (cname, rgba) in enumerate(stripe_colors):
            sz = z0 + bh - 0.0004 - (idx + 0.5) * sh
            smesh = bpy.data.meshes.new(f"JES68K_Badge_Stripe_{cname}")
            bm = bmesh.new()
            bmesh.ops.create_cube(
                bm, size=1.0,
                matrix=mathutils.Matrix.Translation((sx, y_face - 0.00018, sz))
                @ mathutils.Matrix.Diagonal((sw, 0.00035, sh * 0.92, 1.0))
            )
            bm.to_mesh(smesh)
            bm.free()
            sobj = bpy.data.objects.new(f"JES68K_Badge_Stripe_{cname}", smesh)
            sobj.data.materials.append(build_simple_mat(f"Mat_Badge_{cname}", rgba, roughness=0.24, metallic=0.05))
            target_col.objects.link(sobj)
            sobj.parent = badge_root

        # Crisp raised satin-silver "MODEL JES-68K" typography right beside the 6-stripe emblem
        tcurve = bpy.data.curves.new("JES68K_Badge_Text", "FONT")
        tcurve.body = "MODEL JES-68K"
        tcurve.size = 0.00205
        tcurve.extrude = 0.00014
        tcurve.space_character = 1.02
        tcurve.align_x = "LEFT"
        tcurve.align_y = "CENTER"
        for fpath in (
            "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
            "/Library/Fonts/Arial Bold.ttf",
            "/System/Library/Fonts/Helvetica.ttc",
        ):
            if os.path.exists(fpath):
                try:
                    tcurve.font = bpy.data.fonts.load(fpath)
                    break
                except Exception:
                    pass
        tobj = bpy.data.objects.new("JES68K_Badge_Text", tcurve)
        tobj.location = (x0 + 0.0064, y_face - 0.00024, z0 + bh * 0.50)
        tobj.rotation_euler = (math.radians(90.0), 0.0, 0.0)
        tobj.data.materials.append(build_simple_mat("Mat_Badge_SilverText", (0.86, 0.88, 0.90, 1.0), roughness=0.22, metallic=0.88))
        target_col.objects.link(tobj)
        tobj.parent = badge_root
        return badge_root

    def build_front_led_cores(parent_empty, target_col):
        """
        5 physically illuminated front-panel SMD LED cores behind the 5 acrylic light-pipes:
          PWR (28mm Green), 68K (35mm Amber), Z80 (42mm Blue), LAN (49mm Green), BT (70mm Royal Blue).
        """
        led_root = make_empty("JES68K_Front_LED_Emitters", target_col, location=(0.0, 0.0, 0.0), parent=parent_empty)
        leds = [
            ("PWR", 28.0, (0.10, 0.95, 0.32, 1.0), 5.5),
            ("68K", 35.0, (1.00, 0.58, 0.06, 1.0), 5.5),
            ("Z80", 42.0, (0.12, 0.44, 0.96, 1.0), 1.4),
            ("LAN", 49.0, (0.10, 0.95, 0.32, 1.0), 5.0),
            ("BT",  70.0, (0.08, 0.48, 1.00, 1.0), 7.5),
        ]
        y_core = -JES68K_CASE_D * 0.5 + 0.0044
        z_core = 0.0104  # PCB_TOP (8.6mm) + 1.8mm lightpipe centerline
        for tag, lx_mm, col, strength in leds:
            x_w = (5.0 + lx_mm) * 0.001 - JES68K_CASE_W * 0.5
            mesh = bpy.data.meshes.new(f"JES68K_LED_Core_{tag}")
            bm = bmesh.new()
            bmesh.ops.create_cone(
                bm, cap_ends=True, cap_tris=False, segments=24,
                radius1=0.00125, radius2=0.00125, depth=0.0014,
                matrix=mathutils.Matrix.Translation((x_w, y_core, z_core))
                @ mathutils.Matrix.Rotation(math.radians(90.0), 4, "X"),
            )
            bm.to_mesh(mesh)
            bm.free()
            obj = bpy.data.objects.new(f"JES68K_LED_Core_{tag}", mesh)
            mat = bpy.data.materials.new(f"Mat_LED_Emit_{tag}")
            mat.use_nodes = True
            bsdf = mat.node_tree.nodes.get("Principled BSDF")
            bsdf.inputs["Base Color"].default_value = col
            bsdf.inputs["Roughness"].default_value = 0.15
            bsdf.inputs["Emission Color"].default_value = col
            bsdf.inputs["Emission Strength"].default_value = strength
            obj.data.materials.append(mat)
            target_col.objects.link(obj)
            obj.parent = led_root
        return led_root

    # -------------------------------------------------------------------------
    # Procedural 3D EDAC 345-064-520-201 64-Pin Sega Genesis Cart Edge Slot
    # -------------------------------------------------------------------------
    def build_genesis_cart_slot(parent_empty, target_col):
        """
        Dimensions matching EDAC 345-064-520-201 (64-pin, 2x32, 2.54mm pitch):
          Body: 91.4 mm (X) x 9.4 mm (Y) x 15.24 mm (Z)
          Slot opening: 83.2 mm (X) x 2.3 mm (Y) x 9.5 mm deep
          Seated on J_CART @ dock-local (x=0.0, y=-0.0220, z=0.0016) above PCB bottom.
        """
        slot_root = make_empty(
            "JES_DG64_J_CART_EDAC64",
            target_col,
            location=(0.0, -0.0220, 0.00156),
            parent=parent_empty,
        )

        # Build main PBT housing with genuine recessed cartridge slot cavity
        mesh = bpy.data.meshes.new("EDAC_64Pin_Housing")
        bm = bmesh.new()

        def add_box(cx, cy, cz, sx, sy, sz):
            mat_t = mathutils.Matrix.Translation((cx, cy, cz)) @ mathutils.Matrix.Diagonal((sx, sy, sz, 1.0))
            bmesh.ops.create_cube(bm, size=1.0, matrix=mat_t)

        W = 0.0914
        D = 0.0094
        H = 0.01524
        slot_w = 0.0832
        slot_d = 0.0023
        floor_h = 0.0052
        wall_t = (D - slot_d) * 0.5      # 3.55 mm front/back walls
        end_w = (W - slot_w) * 0.5       # 4.10 mm left/right end blocks

        # Lower solid base
        add_box(0.0, 0.0, floor_h * 0.5, W, D, floor_h)
        # Front & rear upper walls forming the slot cavity
        upper_h = H - floor_h
        add_box(0.0, -(slot_d * 0.5 + wall_t * 0.5), floor_h + upper_h * 0.5, W, wall_t, upper_h)
        add_box(0.0, +(slot_d * 0.5 + wall_t * 0.5), floor_h + upper_h * 0.5, W, wall_t, upper_h)
        # Left & right end posts
        add_box(-(slot_w * 0.5 + end_w * 0.5), 0.0, floor_h + upper_h * 0.5, end_w, slot_d, upper_h)
        add_box(+(slot_w * 0.5 + end_w * 0.5), 0.0, floor_h + upper_h * 0.5, end_w, slot_d, upper_h)
        # Subtle top outer lip molding
        add_box(0.0, -(D * 0.5 + 0.0003), H - 0.0012, W + 0.0006, 0.0006, 0.0020)
        add_box(0.0, +(D * 0.5 + 0.0003), H - 0.0012, W + 0.0006, 0.0006, 0.0020)

        bm.to_mesh(mesh)
        bm.free()
        body_obj = bpy.data.objects.new("JES_DG64_J_CART_Body", mesh)
        body_obj.data.materials.append(mat_edac_pbt)
        target_col.objects.link(body_obj)
        body_obj.parent = slot_root

        # Add 64 gleaming gold phosphor-bronze leaf contacts inside the card edge slot (2 rows x 32 @ 2.54 mm)
        pins_mesh = bpy.data.meshes.new("EDAC_64Pin_Contacts")
        bm_p = bmesh.new()
        pitch = 0.00254
        for i in range(32):
            px = (i - 15.5) * pitch
            for side in (-1.0, 1.0):
                py = side * 0.00085
                mat_c = mathutils.Matrix.Translation((px, py, floor_h + 0.0046)) @ mathutils.Matrix.Diagonal(
                    (0.0010, 0.00045, 0.0086, 1.0)
                )
                bmesh.ops.create_cube(bm_p, size=1.0, matrix=mat_c)
        bm_p.to_mesh(pins_mesh)
        bm_p.free()
        pins_obj = bpy.data.objects.new("JES_DG64_J_CART_GoldContacts", pins_mesh)
        pins_obj.data.materials.append(mat_edac_gold)
        target_col.objects.link(pins_obj)
        pins_obj.parent = slot_root
        return slot_root

    # -------------------------------------------------------------------------
    # 1. Assemble JES-68K Rev 0.1 Motherboard (centered at world X=0, Y=0)
    # -------------------------------------------------------------------------
    print("  [Scene] Importing JES-68K Rev 0.1 Motherboard GLB ...")
    jes68k_pcb_root = make_empty(
        "JES68K_Motherboard_Root",
        col_jes68k_pcb,
        location=(0.0, 0.0, JES68K_PCB_Z),
    )
    import_kicad_glb(
        JES68K_GLB,
        jes68k_pcb_root,
        col_jes68k_pcb,
        prefix="JES68K",
        offset_xyz=(-JES68K_PCB_CX_GLB, -JES68K_PCB_CY_GLB, 0.0),
    )

    # -------------------------------------------------------------------------
    # 2. Assemble JES-DG64 Genesis Cart Dock (beside JES-68K)
    # -------------------------------------------------------------------------
    print("  [Scene] Importing JES-DG64 Genesis Cart Dock GLB ...")
    dg64_system_root = make_empty(
        "JES_DG64_System_Pivot",
        col_dg64_pcb,
        location=DG64_WORLD_POS,
        rotation_deg=(0.0, 0.0, DG64_WORLD_ROT_Z_DEG),
    )
    dg64_pcb_root = make_empty(
        "JES_DG64_PCB_Root",
        col_dg64_pcb,
        location=(0.0, 0.0, DG64_PCB_Z),
        parent=dg64_system_root,
    )
    import_kicad_glb(
        DG64_GLB,
        dg64_pcb_root,
        col_dg64_pcb,
        prefix="DG64",
        offset_xyz=(-DG64_PCB_CX_GLB, -DG64_PCB_CY_GLB, 0.0),
    )
    build_genesis_cart_slot(dg64_pcb_root, col_dg64_pcb)

    # -------------------------------------------------------------------------
    # 3. Assemble JES-68K Snow White Enclosure (Frame 1 Assembled -> Frame 30 Exploded)
    # -------------------------------------------------------------------------
    print("  [Scene] Importing JES-68K & JES-DG64 Snow White Enclosures ...")
    jes68k_case_root = make_empty("JES68K_Case_Root", col_jes68k_case, location=(0.0, 0.0, 0.0))
    jes68k_case_off = (-JES68K_CASE_W * 0.5, -JES68K_CASE_D * 0.5, 0.0)
    # OpenSCAD exports PART=="top" flipped 180 deg around X for support-free PEI printing:
    #   p_stl = (x, CASE_D - y, CASE_H - z)  -> invert with Rx(180) + (-W/2, +D/2, +H)!
    jes68k_top_off = (-JES68K_CASE_W * 0.5, +JES68K_CASE_D * 0.5, JES68K_CASE_H)

    jes68k_bot = import_case_stl(
        os.path.join(STL_DIR, "jes68k_console_bottom.stl"),
        "JES68K_Case_Bottom", col_jes68k_case, jes68k_case_root, jes68k_case_off, mat_platinum
    )
    jes68k_btns = import_case_stl(
        os.path.join(STL_DIR, "jes68k_console_buttons.stl"),
        "JES68K_Case_Buttons", col_jes68k_case, jes68k_case_root, jes68k_case_off, mat_button
    )
    # Console lightpipes sit horizontally in the lower front bezel (z=10.4mm, below SPLIT_Z=15.5mm)
    jes68k_pipes = import_case_stl(
        os.path.join(STL_DIR, "jes68k_console_lightpipes.stl"),
        "JES68K_Case_Lightpipes", col_jes68k_case, jes68k_case_root, jes68k_case_off, mat_pipe
    )
    build_front_led_cores(jes68k_case_root, col_jes68k_case)
    # Explodable lid sub-assembly (right-side-up top shell + 360-deg charcoal waist trim + heritage badge)
    jes68k_lid_pivot = make_empty("JES68K_Lid_Explode_Pivot", col_jes68k_case, location=(0.0, 0.0, 0.0), parent=jes68k_case_root)
    jes68k_top = import_case_stl(
        os.path.join(STL_DIR, "jes68k_console_top.stl"),
        "JES68K_Case_Top", col_jes68k_case, jes68k_lid_pivot, jes68k_top_off, mat_platinum, rotation_deg=(180.0, 0.0, 0.0)
    )
    jes68k_trim = import_case_stl(
        os.path.join(STL_DIR, "jes68k_console_trim.stl"),
        "JES68K_Case_Trim", col_jes68k_case, jes68k_lid_pivot, jes68k_case_off, mat_trim
    )
    build_front_heritage_badge(jes68k_lid_pivot, col_jes68k_case)

    # -------------------------------------------------------------------------
    # 4. Assemble JES-DG64 Snow White Enclosure
    # -------------------------------------------------------------------------
    dg64_case_root = make_empty(
        "JES_DG64_Case_Root",
        col_dg64_case,
        location=DG64_WORLD_POS,
        rotation_deg=(0.0, 0.0, DG64_WORLD_ROT_Z_DEG),
    )
    dg64_case_off = (-DG64_CASE_W * 0.5, -DG64_CASE_D * 0.5, 0.0)
    dg64_top_off = (-DG64_CASE_W * 0.5, +DG64_CASE_D * 0.5, DG64_CASE_H)

    dg64_bot = import_case_stl(
        os.path.join(STL_DIR, "jes_dg64_dock_bottom.stl"),
        "JES_DG64_Case_Bottom", col_dg64_case, dg64_case_root, dg64_case_off, mat_platinum
    )
    dg64_btns = import_case_stl(
        os.path.join(STL_DIR, "jes_dg64_dock_buttons.stl"),
        "JES_DG64_Case_Buttons", col_dg64_case, dg64_case_root, dg64_case_off, mat_button
    )
    dg64_lid_pivot = make_empty("JES_DG64_Lid_Explode_Pivot", col_dg64_case, location=(0.0, 0.0, 0.0), parent=dg64_case_root)
    dg64_top = import_case_stl(
        os.path.join(STL_DIR, "jes_dg64_dock_top.stl"),
        "JES_DG64_Case_Top", col_dg64_case, dg64_lid_pivot, dg64_top_off, mat_platinum, rotation_deg=(180.0, 0.0, 0.0)
    )
    dg64_trim = import_case_stl(
        os.path.join(STL_DIR, "jes_dg64_dock_trim.stl"),
        "JES_DG64_Case_Trim", col_dg64_case, dg64_lid_pivot, dg64_case_off, mat_trim
    )
    dg64_pipes = import_case_stl(
        os.path.join(STL_DIR, "jes_dg64_dock_lightpipes.stl"),
        "JES_DG64_Case_Lightpipes", col_dg64_case, dg64_lid_pivot, dg64_case_off, mat_pipe
    )

    # Keyframe smooth Assembled (Frame 1) -> Exploded (Frame 30) animation
    def animate_explode_z(obj, z_assembled: float, z_exploded: float):
        obj.location.z = z_assembled
        obj.keyframe_insert(data_path="location", index=2, frame=1)
        obj.location.z = z_exploded
        obj.keyframe_insert(data_path="location", index=2, frame=30)

    # Frame 1: Fully seated & closed. Frame 30: Clean architectural exploded stack!
    animate_explode_z(jes68k_lid_pivot, 0.0, 0.062)
    animate_explode_z(jes68k_trim, 0.0, -0.022)        # Charcoal accent band hovers cleanly below lifted lid
    animate_explode_z(dg64_lid_pivot, 0.0, 0.054)
    animate_explode_z(dg64_trim, 0.0, -0.016)
    animate_explode_z(dg64_pipes, 0.0, 0.016)         # Vertical acrylic lightpipes float above dock roof

    # -------------------------------------------------------------------------
    # 5. Studio Rig: Seamless Cyclorama Floor, 3-Point Softboxes, World, 4 Cameras
    # -------------------------------------------------------------------------
    def build_cyclorama():
        # Symmetric studio U-sweep: flat floor across [-0.55, +0.55] curving smoothly up on
        # BOTH -Y and +Y sides so Front-Iso AND Rear-I/O cameras see a seamless backdrop!
        mesh = bpy.data.meshes.new("Studio_Cyclorama_Mesh")
        bm = bmesh.new()

        width = 3.2
        flat_half = 0.55
        arc_r = 0.42
        arc_steps = 16
        wall_h = 0.75

        profile = [(-(flat_half + arc_r), arc_r + wall_h)]
        for i in range(arc_steps, 0, -1):
            ang = (math.pi * 0.5) * (i / arc_steps)
            py = -(flat_half + arc_r * math.sin(ang))
            pz = arc_r * (1.0 - math.cos(ang))
            profile.append((py, pz))
        profile.append((-flat_half, 0.0))
        profile.append((+flat_half, 0.0))
        for i in range(1, arc_steps + 1):
            ang = (math.pi * 0.5) * (i / arc_steps)
            py = +(flat_half + arc_r * math.sin(ang))
            pz = arc_r * (1.0 - math.cos(ang))
            profile.append((py, pz))
        profile.append((+(flat_half + arc_r), arc_r + wall_h))

        prev_edge = None
        for py, pz in profile:
            v0 = bm.verts.new((-width * 0.5, py, pz))
            v1 = bm.verts.new((+width * 0.5, py, pz))
            if prev_edge is not None:
                bm.faces.new((prev_edge[0], prev_edge[1], v1, v0))
            prev_edge = (v0, v1)

        bm.to_mesh(mesh)
        bm.free()
        for poly in mesh.polygons:
            poly.use_smooth = True

        obj = bpy.data.objects.new("Studio_Cyclorama", mesh)
        obj.data.materials.append(mat_cyc)
        col_studio.objects.link(obj)
        obj.hide_select = True
        return obj

    build_cyclorama()

    # Soft neutral studio World dome (rich metallic reflections without washing out shadows)
    world = bpy.data.worlds.new("JES68K_Studio_World")
    scene.world = world
    if not world.use_nodes:
        world.use_nodes = True
    wnt = world.node_tree
    bg = wnt.nodes.get("Background")
    if bg:
        bg.inputs["Color"].default_value = (0.14, 0.16, 0.21, 1.0)
        bg.inputs["Strength"].default_value = 0.28

    def aim_at(obj, target_xyz):
        direction = mathutils.Vector(target_xyz) - obj.location
        rot_quat = direction.to_track_quat("-Z", "Y")
        obj.rotation_euler = rot_quat.to_euler()

    def add_softbox(name, loc, target, energy, size_x, size_y, color=(1.0, 1.0, 1.0)):
        ldata = bpy.data.lights.new(name=name, type="AREA")
        ldata.shape = "RECTANGLE"
        ldata.size = size_x
        ldata.size_y = size_y
        ldata.energy = energy
        ldata.color = color
        if hasattr(ldata, "spread"):
            ldata.spread = math.radians(100.0)
        lobj = bpy.data.objects.new(name=name, object_data=ldata)
        lobj.location = loc
        col_studio.objects.link(lobj)
        aim_at(lobj, target)
        return lobj

    # Calibrated 3-point + rear accent tabletop product lighting (properly scaled for 15cm PCB!)
    add_softbox("Light_Key_WarmSoftbox",   (-0.46, -0.46, 0.54), (0.04, 0.0, 0.015), energy=5.2, size_x=0.45, size_y=0.34, color=(1.00, 0.96, 0.90))
    add_softbox("Light_Fill_CoolSoftbox",  (0.56, -0.34, 0.40),  (0.04, 0.0, 0.015), energy=2.0, size_x=0.52, size_y=0.40, color=(0.86, 0.93, 1.00))
    add_softbox("Light_Rim_OverheadStrip", (0.04, 0.48, 0.44),   (0.04, 0.0, 0.015), energy=3.4, size_x=0.68, size_y=0.22, color=(0.94, 0.97, 1.00))
    add_softbox("Light_RearIO_Accent",     (0.22, 0.42, 0.18),   (0.00, 0.05, 0.015), energy=1.4, size_x=0.34, size_y=0.16, color=(1.00, 0.96, 0.90))

    def add_camera(name, loc, target, lens_mm=65.0, dof_fstop=16.0, use_dof=False):
        cdata = bpy.data.cameras.new(name=name)
        cdata.lens = lens_mm
        cdata.sensor_width = 36.0
        cdata.clip_start = 0.005
        cdata.clip_end = 10.0
        if use_dof:
            cdata.dof.use_dof = True
            cdata.dof.focus_distance = (mathutils.Vector(target) - mathutils.Vector(loc)).length
            cdata.dof.aperture_fstop = dof_fstop
        cobj = bpy.data.objects.new(name=name, object_data=cdata)
        cobj.location = loc
        col_studio.objects.link(cobj)
        aim_at(cobj, target)
        return cobj

    # 4 Curated Studio Cameras (edge-to-edge sharp, generous architectural framing):
    # 1. Hero Front-Left Isometric of JES-68K Motherboard (mirrors jes68k_rev01_iso.png angle!)
    cam_pcb_iso = add_camera(
        "Cam_01_Hero_PCB_Iso",
        loc=(-0.175, -0.300, 0.265),
        target=(0.000, -0.002, 0.006),
        lens_mm=60.0,
        use_dof=False,
    )
    # 2. Rear-Right I/O Isometric of JES-68K Motherboard (mirrors jes68k_rev01_iso_rear.png!)
    cam_rear_iso = add_camera(
        "Cam_02_Rear_IO_Iso",
        loc=(0.155, 0.295, 0.250),
        target=(-0.002, 0.005, 0.008),
        lens_mm=60.0,
        use_dof=False,
    )
    # 3. Full Dual-System Exploded Studio Hero (JES-68K + JES-DG64 in Snow White Enclosures, Frame 30)
    cam_exploded = add_camera(
        "Cam_03_Exploded_System",
        loc=(-0.220, -0.525, 0.375),
        target=(0.072, -0.005, 0.044),
        lens_mm=56.0,
        use_dof=False,
    )
    # 4. Full Dual-System Assembled Desktop Hero (Frame 1)
    cam_assembled = add_camera(
        "Cam_04_Assembled_System",
        loc=(-0.215, -0.490, 0.285),
        target=(0.062, -0.008, 0.018),
        lens_mm=53.0,
        use_dof=False,
    )
    # 5. Solo JES-68K Snow White Console Front-3/4 Hero Closeup (Heritage Badge + 5 Glowing LEDs incl. Blue BT + microSD!)
    cam_case_hero = add_camera(
        "Cam_05_Case_Hero_Front",
        loc=(-0.155, -0.295, 0.145),
        target=(0.002, -0.006, 0.018),
        lens_mm=62.0,
        use_dof=False,
    )
    # 6. Solo JES-68K Snow White Console Rear-3/4 I/O Showcase (All 8 Flush Rear Ports!)
    cam_case_rear = add_camera(
        "Cam_06_Case_Rear_IO",
        loc=(0.150, 0.295, 0.140),
        target=(-0.002, 0.004, 0.018),
        lens_mm=62.0,
        use_dof=False,
    )

    # Helper to toggle collection viewport + render visibility cleanly
    def set_col_visible(col, visible: bool):
        col.hide_render = not visible
        col.hide_viewport = not visible

    # -------------------------------------------------------------------------
    # Render Studio Previews (Cycles Metal GPU)
    # -------------------------------------------------------------------------
    if not args.no_render:
        # A. Bare JES-68K Motherboard Hero Isometric (matches & elevates jes68k_rev01_iso.png)
        if "pcb_iso" in args.views:
            set_col_visible(col_jes68k_pcb, True)
            set_col_visible(col_dg64_pcb, False)
            set_col_visible(col_jes68k_case, False)
            set_col_visible(col_dg64_case, False)
            # Seat bare PCB gently on the studio cyclorama (pins kissing Z=0)
            jes68k_pcb_root.location.z = 0.00145
            scene.frame_set(1)
            scene.camera = cam_pcb_iso
            scene.render.filepath = os.path.join(RENDERS_DIR, "jes68k_blender_pcb_iso.png")
            print(f"  [Cycles] Rendering {os.path.basename(scene.render.filepath)} ...")
            bpy.ops.render.render(write_still=True)

        # B. Bare JES-68K Rear I/O Isometric (matches & elevates jes68k_rev01_iso_rear.png)
        if "rear_iso" in args.views:
            set_col_visible(col_jes68k_pcb, True)
            set_col_visible(col_dg64_pcb, False)
            set_col_visible(col_jes68k_case, False)
            set_col_visible(col_dg64_case, False)
            jes68k_pcb_root.location.z = 0.00145
            scene.frame_set(1)
            scene.camera = cam_rear_iso
            scene.render.filepath = os.path.join(RENDERS_DIR, "jes68k_blender_rear_iso.png")
            print(f"  [Cycles] Rendering {os.path.basename(scene.render.filepath)} ...")
            bpy.ops.render.render(write_still=True)

        # Restore exact mechanical PCB height inside Snow White case!
        jes68k_pcb_root.location.z = JES68K_PCB_Z

        # C. Full Exploded System (JES-68K + JES-DG64 + Snow White Enclosures, Frame 30)
        if "exploded" in args.views:
            set_col_visible(col_jes68k_pcb, True)
            set_col_visible(col_dg64_pcb, True)
            set_col_visible(col_jes68k_case, True)
            set_col_visible(col_dg64_case, True)
            scene.frame_set(30)
            scene.camera = cam_exploded
            scene.render.filepath = os.path.join(RENDERS_DIR, "jes68k_blender_exploded.png")
            print(f"  [Cycles] Rendering {os.path.basename(scene.render.filepath)} ...")
            bpy.ops.render.render(write_still=True)

        # D. Full Assembled System (JES-68K + JES-DG64 Closed Snow White Desktop Duo, Frame 1)
        if "assembled" in args.views:
            set_col_visible(col_jes68k_pcb, True)
            set_col_visible(col_dg64_pcb, True)
            set_col_visible(col_jes68k_case, True)
            set_col_visible(col_dg64_case, True)
            scene.frame_set(1)
            scene.camera = cam_assembled
            scene.render.filepath = os.path.join(RENDERS_DIR, "jes68k_blender_assembled.png")
            print(f"  [Cycles] Rendering {os.path.basename(scene.render.filepath)} ...")
            bpy.ops.render.render(write_still=True)

        # E. Solo JES-68K Snow White Console Front Hero (Badge + 5 Glowing LEDs + microSD Floppy Slot, Frame 1)
        if "case_hero" in args.views:
            set_col_visible(col_jes68k_pcb, True)
            set_col_visible(col_dg64_pcb, False)
            set_col_visible(col_jes68k_case, True)
            set_col_visible(col_dg64_case, False)
            scene.frame_set(1)
            scene.camera = cam_case_hero
            scene.render.filepath = os.path.join(RENDERS_DIR, "jes68k_blender_case_hero.png")
            print(f"  [Cycles] Rendering {os.path.basename(scene.render.filepath)} ...")
            bpy.ops.render.render(write_still=True)

        # F. Solo JES-68K Snow White Console Rear I/O Fascia (All 8 Flush Rear Ports, Frame 1)
        if "case_rear" in args.views:
            set_col_visible(col_jes68k_pcb, True)
            set_col_visible(col_dg64_pcb, False)
            set_col_visible(col_jes68k_case, True)
            set_col_visible(col_dg64_case, False)
            scene.frame_set(1)
            scene.camera = cam_case_rear
            scene.render.filepath = os.path.join(RENDERS_DIR, "jes68k_blender_case_rear.png")
            print(f"  [Cycles] Rendering {os.path.basename(scene.render.filepath)} ...")
            bpy.ops.render.render(write_still=True)

    # -------------------------------------------------------------------------
    # Restore Full Scene State & Save Packed blender/jes68k_studio.blend
    # -------------------------------------------------------------------------
    jes68k_pcb_root.location.z = JES68K_PCB_Z
    set_col_visible(col_jes68k_pcb, True)
    set_col_visible(col_dg64_pcb, True)
    set_col_visible(col_jes68k_case, True)
    set_col_visible(col_dg64_case, True)
    scene.frame_set(30)  # Open directly to the Exploded Hero view (Shift+Left -> Frame 1 Assembled!)
    scene.camera = cam_exploded

    # Pack any external resources and save cleanly
    try:
        bpy.ops.file.pack_all()
    except Exception:
        pass
    bpy.ops.wm.save_as_mainfile(filepath=BLEND_OUT, compress=True)
    size_mb = os.path.getsize(BLEND_OUT) / (1024 * 1024)
    print(f"  [Blender] Saved packed & compressed studio scene -> {BLEND_OUT} ({size_mb:.1f} MB)")


if __name__ == "__main__":
    if "--inside-blender" in sys.argv:
        run_inside_blender()
    else:
        run_host_driver()
