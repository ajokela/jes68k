"""Auto-configure Cycles GPU rendering across macOS (Metal) and Linux/Windows (HIP+HIP-RT / OptiX / CUDA).

Safe to import from Blender scripts run either via `blender --python ...` or `exec(open(...).read())`.
Environment overrides:
  BELLS_CYCLES_DEVICE=CPU        -> Force CPU rendering
  BELLS_CYCLES_BACKEND=CUDA      -> Pin a specific backend (METAL / HIP / OPTIX / CUDA / ONEAPI)
  BELLS_GPU_INDEX=0              -> Pin a specific GPU index within that backend (0-based)
"""
from __future__ import annotations

import os
import platform
import bpy


def configure_cycles_gpu(scene=None, quiet: bool = False):
    """Enable the best available Cycles GPU backend on this machine, with safe CPU fallback."""
    if scene is None:
        scene = bpy.context.scene

    forced = os.environ.get("BELLS_CYCLES_DEVICE", "").strip().upper()
    if forced == "CPU":
        scene.cycles.device = "CPU"
        if not quiet:
            print("[cycles] Forced CPU via BELLS_CYCLES_DEVICE=CPU", flush=True)
        return ("CPU", "CPU", ["CPU"])

    try:
        prefs = bpy.context.preferences.addons["cycles"].preferences
    except Exception as exc:
        scene.cycles.device = "CPU"
        if not quiet:
            print(f"[cycles] Cycles preferences unavailable ({exc}); falling back to CPU", flush=True)
        return ("CPU", "CPU", ["CPU"])

    forced_backend = os.environ.get("BELLS_CYCLES_BACKEND", "").strip().upper()
    if forced_backend:
        candidates = (forced_backend,)
    elif platform.system() == "Darwin":
        candidates = ("METAL",)
    else:
        candidates = ("OPTIX", "HIP", "CUDA", "ONEAPI")

    gpu_index_env = os.environ.get("BELLS_GPU_INDEX", "").strip()
    gpu_index = int(gpu_index_env) if gpu_index_env.isdigit() else None

    for backend in candidates:
        try:
            prefs.compute_device_type = backend
            if backend == "HIP" and hasattr(prefs, "use_hiprt"):
                prefs.use_hiprt = True
            if backend == "METAL" and hasattr(prefs, "kernel_optimization_level"):
                # Avoid Blender 5.2 async Metal shader-specialization compile race on headless CLI chunks
                prefs.kernel_optimization_level = "OFF"
            prefs.get_devices()
        except Exception:
            continue

        gpu_devs = [d for d in prefs.devices if d.type == backend]
        if not gpu_devs:
            continue

        selected = [gpu_devs[gpu_index]] if (gpu_index is not None and gpu_index < len(gpu_devs)) else gpu_devs
        selected_set = set(selected)
        for d in prefs.devices:
            d.use = (d in selected_set)

        scene.cycles.device = "GPU"
        label = f"{backend}+RT" if (backend == "HIP" and getattr(prefs, "use_hiprt", False)) else backend
        names = [d.name for d in selected]
        if not quiet:
            print(f"[cycles] GPU enabled: {label} ({', '.join(names)})", flush=True)
        return ("GPU", label, names)

    scene.cycles.device = "CPU"
    if not quiet:
        print("[cycles] No supported GPU device found; using CPU", flush=True)
    return ("CPU", "CPU", ["CPU"])
