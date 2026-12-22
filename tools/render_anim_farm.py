#!/usr/bin/env python3
"""
Multi-Node 6-GPU Blender 5.2 Distributed Animation Render Farm + FFmpeg MP4 Encoder
===================================================================================
Distributes Cycles animation frames across:
  - Local macOS    : Apple M3 Max (40-core METAL GPU)
  - user@build-host : AMD Ryzen AI Max+ 395 Strix Halo (HIP+RT, /usr/local/bin/blender)
  - user@gpu-host : 4x NVIDIA Tesla P40 (CUDA, 4 parallel workers GPU 0..3, blender)

Each worker runs headless Blender 5.2 using tools/blender_gpu.py for exact GPU selection,
skips any frame PNG already on disk (safe resume!), syncs finished frames back locally,
verifies 100% frame completeness, and encodes a crisp H.264 High Profile yuv420p MP4.

Usage:
    python3 tools/render_anim_farm.py --bench       # 1-frame benchmark on all 3 nodes
    python3 tools/render_anim_farm.py               # render all 300 frames + encode MP4
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
import threading
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
BLEND_FILE = REPO_ROOT / "blender" / "jes16_6layer_anim_720p.blend"
GPU_SCRIPT = REPO_ROOT / "tools" / "blender_gpu.py"
FRAMES_DIR = REPO_ROOT / "blender" / "anim_frames_720p"
MP4_OUT = REPO_ROOT / "blender" / "renders" / "jes16_6layer_exploded_720p.mp4"

LOCAL_BLENDER = "/Applications/Blender.app/Contents/MacOS/Blender"
STRIX_HOST = "user@build-host"
STRIX_BLENDER = "/usr/local/bin/blender"
P40_HOST = "user@gpu-host"
P40_BLENDER = "blender"
REMOTE_DIR = "/tmp/jes16_anim_720p"

# Small Python runner executed inside Blender on every worker to enable exact GPU & render [f_start..f_end]
WORKER_PY = r"""
import importlib.util, os, sys, time
import bpy

gpu_py = os.environ["JES_GPU_PY"]
spec = importlib.util.spec_from_file_location("blender_gpu", gpu_py)
gpu_mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gpu_mod)

scene = bpy.context.scene
info = gpu_mod.configure_cycles_gpu(scene)
print(f"[worker:{os.environ.get('JES_WORKER_NAME','?')}] GPU={info}", flush=True)

f_start = int(os.environ["JES_F_START"])
f_end = int(os.environ["JES_F_END"])
out_dir = os.environ["JES_OUT_DIR"]
os.makedirs(out_dir, exist_ok=True)

t0 = time.time()
rendered = 0
for f in range(f_start, f_end + 1):
    fp = os.path.join(out_dir, f"frame_{f:04d}.png")
    if os.path.exists(fp) and os.path.getsize(fp) > 10000:
        continue
    scene.frame_set(f)
    scene.render.filepath = fp
    bpy.ops.render.render(write_still=True)
    rendered += 1
    if rendered == 1 or rendered % 10 == 0 or f == f_end:
        el = time.time() - t0
        rate = el / max(1, rendered)
        print(f"[worker:{os.environ.get('JES_WORKER_NAME','?')}] frame {f:04d}/{f_end:04d} ({rendered} done, {rate:.2f}s/f)", flush=True)
"""


def stage_remote(host: str):
    """Upload the packed .blend, blender_gpu.py, and worker runner to remote /tmp/jes16_anim_720p."""
    subprocess.run(["ssh", "-o", "ConnectTimeout=5", host, f"mkdir -p {REMOTE_DIR}/frames"], check=True)
    runner_local = FRAMES_DIR / "_worker_render.py"
    FRAMES_DIR.mkdir(parents=True, exist_ok=True)
    runner_local.write_text(WORKER_PY, encoding="utf-8")
    subprocess.run(
        [
            "rsync", "-az",
            str(BLEND_FILE),
            str(GPU_SCRIPT),
            str(runner_local),
            f"{host}:{REMOTE_DIR}/",
        ],
        check=True,
    )
    print(f"  [stage] Uploaded {BLEND_FILE.name} ({BLEND_FILE.stat().st_size/1e6:.1f} MB) -> {host}:{REMOTE_DIR}/", flush=True)


def run_worker_local(name: str, f_start: int, f_end: int, out_dir: Path) -> tuple[str, int, float]:
    runner = FRAMES_DIR / "_worker_render.py"
    runner.write_text(WORKER_PY, encoding="utf-8")
    env = os.environ.copy()
    env.update({
        "JES_GPU_PY": str(GPU_SCRIPT),
        "JES_WORKER_NAME": name,
        "JES_F_START": str(f_start),
        "JES_F_END": str(f_end),
        "JES_OUT_DIR": str(out_dir),
    })
    t0 = time.time()
    proc = subprocess.run(
        [LOCAL_BLENDER, "--background", str(BLEND_FILE), "--python", str(runner)],
        env=env,
        capture_output=True,
        text=True,
    )
    dt = time.time() - t0
    for line in proc.stdout.splitlines():
        if line.startswith("[worker:") or line.startswith("[cycles]"):
            print("  " + line, flush=True)
    if proc.returncode != 0:
        print(f"  [ERR] {name} rc={proc.returncode}:\n{proc.stderr[-600:]}", file=sys.stderr, flush=True)
    return (name, proc.returncode, dt)


def run_worker_remote(
    name: str, host: str, blender_bin: str, f_start: int, f_end: int,
    backend: str | None = None, gpu_index: int | None = None,
) -> tuple[str, int, float]:
    env_parts = [
        f"JES_GPU_PY={REMOTE_DIR}/blender_gpu.py",
        f"JES_WORKER_NAME={name}",
        f"JES_F_START={f_start}",
        f"JES_F_END={f_end}",
        f"JES_OUT_DIR={REMOTE_DIR}/frames",
    ]
    if backend:
        env_parts.append(f"BELLS_CYCLES_BACKEND={backend}")
    if gpu_index is not None:
        env_parts.append(f"BELLS_GPU_INDEX={gpu_index}")
    remote_cmd = (
        f"{' '.join(env_parts)} {blender_bin} --background "
        f"{REMOTE_DIR}/{BLEND_FILE.name} --python {REMOTE_DIR}/_worker_render.py"
    )
    t0 = time.time()
    proc = subprocess.run(["ssh", "-o", "ConnectTimeout=8", host, remote_cmd], capture_output=True, text=True)
    dt = time.time() - t0
    for line in proc.stdout.splitlines():
        if line.startswith("[worker:") or line.startswith("[cycles]"):
            print("  " + line, flush=True)
    if proc.returncode != 0:
        print(f"  [ERR] {name} ({host}) rc={proc.returncode}:\n{proc.stderr[-600:]}", file=sys.stderr, flush=True)
    return (name, proc.returncode, dt)


def bench_all() -> dict[str, float]:
    """Benchmark 1 frame (Frame 105) in parallel on Local M3 Max, Strix Halo, and 1x P40."""
    print("=== Staging & Benchmarking 1 frame (Frame 105) on all 3 nodes ===", flush=True)
    bench_dir = FRAMES_DIR / "_bench"
    bench_dir.mkdir(parents=True, exist_ok=True)
    for f in bench_dir.glob("*.png"):
        f.unlink()

    stage_remote(STRIX_HOST)
    stage_remote(P40_HOST)
    subprocess.run(["ssh", STRIX_HOST, f"rm -f {REMOTE_DIR}/frames/frame_0105.png"], check=False)
    subprocess.run(["ssh", P40_HOST, f"rm -f {REMOTE_DIR}/frames/frame_0105.png"], check=False)

    results: dict[str, tuple[int, float]] = {}

    def _run(key, fn):
        _, rc, dt = fn()
        results[key] = (rc, dt)

    threads = [
        threading.Thread(target=_run, args=("m3max", lambda: run_worker_local("m3max-bench", 105, 105, bench_dir))),
        threading.Thread(target=_run, args=("strix", lambda: run_worker_remote("strix-bench", STRIX_HOST, STRIX_BLENDER, 105, 105, backend="HIP"))),
        threading.Thread(target=_run, args=("p40_0", lambda: run_worker_remote("p40_0-bench", P40_HOST, P40_BLENDER, 105, 105, backend="CUDA", gpu_index=0))),
    ]
    for th in threads:
        th.start()
    for th in threads:
        th.join()

    print("\n=== Benchmark Results (Frame 105, 1280x720, 48 samples) ===", flush=True)
    speeds = {}
    for k, (rc, dt) in results.items():
        status = "OK" if rc == 0 else f"FAIL(rc={rc})"
        print(f"  {k:8s}: {status:12s} {dt:.2f}s", flush=True)
        if rc == 0:
            speeds[k] = dt
    return speeds


def render_farm(total_frames: int = 300, use_strix: bool = True, use_p40: bool = True):
    FRAMES_DIR.mkdir(parents=True, exist_ok=True)

    # Probe & stage healthy remote nodes
    active_workers: list[tuple[str, float, callable]] = []
    # Weights (approximate relative throughput; refined via quick bench!)
    speeds = bench_all()

    # Clear remote bench frame so fresh full render uses exact shard assignments
    if "strix" in speeds and use_strix:
        subprocess.run(["ssh", STRIX_HOST, f"rm -f {REMOTE_DIR}/frames/frame_*.png"], check=False)
    if "p40_0" in speeds and use_p40:
        subprocess.run(["ssh", P40_HOST, f"rm -f {REMOTE_DIR}/frames/frame_*.png"], check=False)

    # Build worker pool with throughput weight = 1 / sec_per_frame
    worker_specs = []
    if "m3max" in speeds:
        worker_specs.append(("m3max", 1.0 / max(1.0, speeds["m3max"]), "local", None, None, None))
    if use_strix and "strix" in speeds:
        worker_specs.append(("strix_hip", 1.0 / max(1.0, speeds["strix"]), "remote", STRIX_HOST, STRIX_BLENDER, ("HIP", None)))
    if use_p40 and "p40_0" in speeds:
        # 4 independent Tesla P40 GPUs!
        w_p40 = 1.0 / max(1.0, speeds["p40_0"])
        for g in range(4):
            worker_specs.append((f"p40_gpu{g}", w_p40, "remote", P40_HOST, P40_BLENDER, ("CUDA", g)))

    if not worker_specs:
        raise RuntimeError("No GPU workers passed benchmark!")

    total_w = sum(s[1] for s in worker_specs)
    assignments = []
    cur = 1
    for idx, spec in enumerate(worker_specs):
        name, w, kind, host, bbin, gpu_cfg = spec
        if idx == len(worker_specs) - 1:
            cnt = total_frames - cur + 1
        else:
            cnt = max(1, round(total_frames * (w / total_w)))
        f0 = cur
        f1 = min(total_frames, cur + cnt - 1)
        cur = f1 + 1
        if f0 <= f1:
            assignments.append((name, f0, f1, kind, host, bbin, gpu_cfg))

    print("\n=== Launching Multi-Node 6-GPU Render Burst ===", flush=True)
    for name, f0, f1, kind, host, _, _ in assignments:
        print(f"  {name:12s} ({host or 'localhost':16s}): frames {f0:04d}..{f1:04d} ({f1-f0+1} frames)", flush=True)

    t_start = time.time()
    outcomes = []

    def _run_assignment(a):
        name, f0, f1, kind, host, bbin, gpu_cfg = a
        if kind == "local":
            res = run_worker_local(name, f0, f1, FRAMES_DIR)
        else:
            backend, gidx = gpu_cfg
            res = run_worker_remote(name, host, bbin, f0, f1, backend=backend, gpu_index=gidx)
        outcomes.append(res)

    threads = [threading.Thread(target=_run_assignment, args=(a,)) for a in assignments]
    for th in threads:
        th.start()
    for th in threads:
        th.join()

    # Pull all remote rendered frames back locally
    remote_hosts = sorted(set(a[4] for a in assignments if a[3] == "remote"))
    for host in remote_hosts:
        print(f"  [sync] Pulling rendered frames from {host}:{REMOTE_DIR}/frames/ ...", flush=True)
        subprocess.run(["rsync", "-az", f"{host}:{REMOTE_DIR}/frames/", str(FRAMES_DIR) + "/"], check=True)

    # Check if any frames failed/missed and render stragglers locally on M3 Max
    missing = [f for f in range(1, total_frames + 1) if not (FRAMES_DIR / f"frame_{f:04d}.png").exists()]
    if missing:
        print(f"  [repair] Rendering {len(missing)} missing frames locally on M3 Max: {missing[:10]} ...", flush=True)
        for f in missing:
            run_worker_local("m3max-repair", f, f, FRAMES_DIR)

    missing_after = [f for f in range(1, total_frames + 1) if not (FRAMES_DIR / f"frame_{f:04d}.png").exists()]
    if missing_after:
        raise RuntimeError(f"Still missing {len(missing_after)} frames: {missing_after[:10]}")

    elapsed = time.time() - t_start
    print(f"\n=== ALL {total_frames} FRAMES COMPLETE in {elapsed:.1f}s ({elapsed/total_frames:.2f}s/frame effective)! ===", flush=True)

    # Encode crisp 720p 30fps H.264 High Profile MP4 (+faststart for instant web/QuickTime playback)
    MP4_OUT.parent.mkdir(parents=True, exist_ok=True)
    ffmpeg_cmd = [
        "/opt/homebrew/bin/ffmpeg", "-y",
        "-framerate", "30",
        "-i", str(FRAMES_DIR / "frame_%04d.png"),
        "-c:v", "libx264",
        "-profile:v", "high",
        "-level", "4.1",
        "-pix_fmt", "yuv420p",
        "-crf", "16",
        "-preset", "slow",
        "-movflags", "+faststart",
        str(MP4_OUT),
    ]
    print(f"  [ffmpeg] Encoding {MP4_OUT.name} ...", flush=True)
    subprocess.run(ffmpeg_cmd, check=True)
    size_mb = MP4_OUT.stat().st_size / (1024 * 1024)
    print(f"  [OK] Encoded {MP4_OUT} ({size_mb:.2f} MB)", flush=True)


def main() -> int:
    p = argparse.ArgumentParser(description="JES-16 6-GPU Multi-Node 720p Animation Render Farm")
    p.add_argument("--bench", action="store_true", help="Only run 1-frame benchmark on all 3 nodes")
    p.add_argument("--frames", type=int, default=300)
    p.add_argument("--no-strix", action="store_true")
    p.add_argument("--no-p40", action="store_true")
    args = p.parse_args()

    if args.bench:
        bench_all()
        return 0
    render_farm(total_frames=args.frames, use_strix=not args.no_strix, use_p40=not args.no_p40)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
