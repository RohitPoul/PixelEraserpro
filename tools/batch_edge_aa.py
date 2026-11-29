#!/usr/bin/env python3
"""
PixelEraser Pro — Multi-Core Lossless Batch Edge Anti-Aliasing / De-Aliasing Tool
==================================================================================
Processes an entire folder of RGBA PNG/WebP/TIFF images across ALL CPU cores with
zero RGB quality loss (preserves original Self-Remembering RGB channels under alpha).

Modes (--level):
  +1 .. +5 : Edge Anti-Aliasing / Softening (smooths jagged cutout edges)
  -1 .. -5 : Reverse Anti-Aliasing / De-Aliasing (tightens soft edges; -5 = crisp binary snap)

Usage:
  Interactive:  python batch_edge_aa.py
  CLI:          python batch_edge_aa.py -i "C:/in_folder" -o "C:/out_folder" -l 2
  De-alias:     python batch_edge_aa.py -i "C:/in_folder" -o "C:/out_folder" -l -5 --recursive
"""

from __future__ import annotations

import argparse
import os
import sys
import time
from concurrent.futures import ProcessPoolExecutor, as_completed
from pathlib import Path
from typing import Tuple

import cv2
import numpy as np

SUPPORTED_EXTS = {".png", ".webp", ".tiff", ".tif"}

# Exact monotonic reverse-aliasing thresholds matching PixelEraser Pro v2.0.8
_REVERSE_LO = (0, 25, 55, 85, 110, 128)
_REVERSE_HI = (255, 230, 200, 170, 145, 128)


def _build_reverse_lut(k: int) -> np.ndarray:
    lut = np.arange(256, dtype=np.uint8)
    lo = _REVERSE_LO[k]
    hi = _REVERSE_HI[k]
    if k == 5:
        lut[:128] = 0
        lut[128:] = 255
    else:
        lut[: lo + 1] = 0
        lut[hi:] = 255
        mid = np.arange(lo + 1, hi, dtype=np.float32)
        t = (mid - lo) / float(hi - lo)
        lut[lo + 1 : hi] = np.clip(np.rint(t * 255.0), 0, 255).astype(np.uint8)
    return lut


def apply_edge_aa(bgra: np.ndarray, level: int) -> np.ndarray:
    """Apply lossless edge anti-aliasing (+1..+5) or reverse-aliasing (-1..-5) to BGRA image."""
    if level == 0 or bgra is None or bgra.ndim != 3 or bgra.shape[2] != 4:
        return bgra

    out = bgra.copy()
    alpha = out[:, :, 3]

    if level < 0:
        k = max(1, min(5, -level))
        lut = _build_reverse_lut(k)
        # Only remap semi-transparent pixels; pure 0 and 255 stay exact
        mask = (alpha > 0) & (alpha < 255)
        if np.any(mask):
            alpha[mask] = lut[alpha[mask]]
        return out

    # Positive (+1..+5): exact PixelEraser Pro edge-only Gaussian anti-aliasing
    lv = max(1, min(5, level))
    morph_size = 2 + lv
    kernel = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (morph_size, morph_size))
    dilated = cv2.dilate(alpha, kernel)
    eroded = cv2.erode(alpha, kernel)
    edge_mask = cv2.subtract(dilated, eroded)

    blur_size = 3 + lv * 4
    if blur_size % 2 == 0:
        blur_size += 1
    blurred = cv2.GaussianBlur(alpha, (blur_size, blur_size), 0)

    nz = edge_mask > 0
    if np.any(nz):
        blend = np.minimum(1.0, (edge_mask[nz].astype(np.float32) / 255.0) * (lv / 3.0))
        a_orig = alpha[nz].astype(np.float32)
        a_blur = blurred[nz].astype(np.float32)
        alpha[nz] = np.clip(a_orig * (1.0 - blend) + a_blur * blend, 0.0, 255.0).astype(np.uint8)

    return out


def _process_one(args: Tuple[str, str, int, int]) -> Tuple[bool, str, str]:
    in_path, out_path, level, png_compression = args
    try:
        # Prevent OpenCV internal threads from oversubscribing when running across all CPU cores
        cv2.setNumThreads(1)

        raw = np.fromfile(in_path, dtype=np.uint8)
        if raw.size == 0:
            return False, in_path, "Empty file"

        img = cv2.imdecode(raw, cv2.IMREAD_UNCHANGED)
        if img is None:
            return False, in_path, "Decode failed"

        if img.ndim == 2:
            img = cv2.cvtColor(img, cv2.COLOR_GRAY2BGRA)
        elif img.shape[2] == 3:
            img = cv2.cvtColor(img, cv2.COLOR_BGR2BGRA)
        elif img.shape[2] != 4:
            return False, in_path, f"Unsupported channels: {img.shape[2]}"

        processed = apply_edge_aa(img, level)

        out_p = Path(out_path)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        ext = out_p.suffix.lower()

        if ext == ".webp":
            ok, encoded = cv2.imencode(".webp", processed, [cv2.IMWRITE_WEBP_QUALITY, 101])
        elif ext in (".tiff", ".tif"):
            ok, encoded = cv2.imencode(".tiff", processed)
        else:
            ok, encoded = cv2.imencode(".png", processed, [cv2.IMWRITE_PNG_COMPRESSION, png_compression])

        if not ok:
            return False, in_path, "Encode failed"

        encoded.tofile(out_path)
        return True, in_path, ""
    except Exception as exc:
        return False, in_path, str(exc)


def collect_images(in_dir: Path, recursive: bool) -> list[Path]:
    iterator = in_dir.rglob("*") if recursive else in_dir.glob("*")
    files = [p for p in iterator if p.is_file() and p.suffix.lower() in SUPPORTED_EXTS]
    files.sort()
    return files


def main() -> int:
    parser = argparse.ArgumentParser(
        description="PixelEraser Pro — Full-CPU Lossless Batch Edge Anti-Aliasing / De-Aliasing"
    )
    parser.add_argument("-i", "--input", help="Input folder containing RGBA images")
    parser.add_argument("-o", "--output", help="Output folder for processed images")
    parser.add_argument(
        "-l", "--level", type=int, default=None,
        help="Edge level: +1..+5 = Anti-Alias / Soften, -1..-5 = Reverse / De-Alias (default: +2)",
    )
    parser.add_argument(
        "-w", "--workers", type=int, default=os.cpu_count() or 4,
        help=f"CPU worker processes (default: all {os.cpu_count() or 4} logical cores)",
    )
    parser.add_argument(
        "-r", "--recursive", action="store_true",
        help="Include subfolders and mirror directory layout in output",
    )
    parser.add_argument(
        "--compression", type=int, default=2, choices=range(0, 10),
        help="Lossless PNG zlib level 0-9 (default: 2 for fast lossless output)",
    )
    args = parser.parse_args()

    in_str = args.input or input("Input folder path: ").strip().strip('"')
    out_str = args.output or input("Output folder path: ").strip().strip('"')

    if args.level is None:
        raw_lvl = input("Edge level (+1..+5 = anti-alias, -1..-5 = de-alias) [default +2]: ").strip()
        level = int(raw_lvl) if raw_lvl else 2
    else:
        level = args.level

    if level == 0 or level < -5 or level > 5:
        print("Error: --level must be between -5 and +5 (non-zero).")
        return 1

    in_dir = Path(in_str).resolve()
    out_dir = Path(out_str).resolve()
    if not in_dir.is_dir():
        print(f"Error: Input folder does not exist: {in_dir}")
        return 1

    images = collect_images(in_dir, args.recursive)
    if not images:
        print(f"No supported RGBA images ({', '.join(sorted(SUPPORTED_EXTS))}) found in {in_dir}")
        return 1

    out_dir.mkdir(parents=True, exist_ok=True)
    workers = max(1, min(args.workers, len(images)))
    mode_label = f"Anti-Alias (+{level})" if level > 0 else f"De-Alias ({level})"

    print(f"\n[PixelEraser Pro Batch] {mode_label}")
    print(f"  Input   : {in_dir}")
    print(f"  Output  : {out_dir}")
    print(f"  Images  : {len(images)}")
    print(f"  Workers : {workers} CPU cores (lossless PNG compression={args.compression})\n")

    jobs = []
    for src in images:
        rel = src.relative_to(in_dir)
        dst = out_dir / rel
        jobs.append((str(src), str(dst), level, args.compression))

    t0 = time.perf_counter()
    done = 0
    failed = 0
    total = len(jobs)

    with ProcessPoolExecutor(max_workers=workers) as pool:
        futures = [pool.submit(_process_one, j) for j in jobs]
        for fut in as_completed(futures):
            ok, path_str, err = fut.result()
            done += 1
            if not ok:
                failed += 1
                print(f"\n  [FAILED] {Path(path_str).name}: {err}")
            elapsed = max(0.001, time.perf_counter() - t0)
            rate = done / elapsed
            eta = (total - done) / rate if rate > 0 else 0.0
            pct = (done * 100.0) / total
            sys.stdout.write(
                f"\r  Progress: {done}/{total} ({pct:5.1f}%) | {rate:5.1f} img/s | ETA {eta:4.1f}s   "
            )
            sys.stdout.flush()

    total_sec = time.perf_counter() - t0
    print(f"\n\nDone! Saved {total - failed}/{total} lossless images in {total_sec:.2f}s ({total / max(0.001, total_sec):.1f} img/s).")
    if failed:
        print(f"Failed: {failed} image(s).")
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
