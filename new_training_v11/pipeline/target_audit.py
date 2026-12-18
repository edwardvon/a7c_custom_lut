"""目标入口自检（移植自上游 training/README.md 的前置核查清单）。

在训练开始前对目标本身做合法性与可拟合性体检，把"静默错目标"前移成记录/告警：

* cube: 灰阶输入 ``(0.0, 0.18, 0.50, 0.80, 1.0)`` 直接过表（README 自检 1），
  记录输出亮度、最大相邻阶跃与端点；灰阶非单调是硬告警；
  0.18 过暗 / 阶跃过大给提示（可能是 S-Log/F-Log/V-Log 技术还原 LUT，
  但也可能是高反差风格 cube，实测 Snapseed Velvia 等会命中该经验规则，
  因此只作提示不阻断；此时应核对来源，必要时改用配对 ST/目标 TIFF）。
* DCP: 读取 ``UniqueCameraModel``/Make/Model 判断是否跨机型（README 自检 2）；
  跨机型 DCP 用 raw 基座且未配 ``--base-dcp`` 时告警，并提示用本机标定配置配对。

``audit_target()`` 只返回描述、告警与提示，不修改目标、不阻断训练；
调用方决定如何展示/落盘（fit_target 把结果写进 manifest 的 ``target.audit``）。
"""
from __future__ import annotations

import re

import numpy as np

GRAY_RAMP = (0.0, 0.18, 0.50, 0.80, 1.0)
_A7C_RE = re.compile(r"ilce[- ]?7c(?![a-z0-9])")


def _unwrap(target):
    while hasattr(target, "inner"):
        target = target.inner
    return target


def is_a7c_profile(profile) -> bool:
    """DCP 的机型字段是否指向 A7C（ILCE-7C）；7CM2/7CR 不算本机。"""
    blob = " ".join((getattr(profile, "make", ""), getattr(profile, "model", ""),
                     getattr(profile, "unique_camera_model", ""))).lower()
    return bool(_A7C_RE.search(blob))


def cube_gray_ramp(cube_target) -> dict:
    """直接用 cube 表渲染灰阶（中性输入落在对角线，与输入空间编码无关）。"""
    from .targets import _LUMA, apply_cube

    ramp = np.asarray(GRAY_RAMP, np.float64)
    rgb = np.stack([ramp, ramp, ramp], axis=1)
    out = apply_cube(rgb, cube_target.size, cube_target.domain_min,
                     cube_target.domain_max, cube_target.table)
    luma = (out @ _LUMA).tolist()
    jumps = np.abs(np.diff(luma)).tolist()
    return dict(inputs=list(GRAY_RAMP),
                outputs=[[round(float(v), 5) for v in row] for row in out],
                luma=[round(float(v), 5) for v in luma],
                max_step=round(float(max(jumps)), 5))


def audit_target(target) -> dict:
    """返回 {kind, ok, warnings, notes, checks}；ok=False 表示有需处理的告警。"""
    inner = _unwrap(target)
    warnings: list[str] = []
    notes: list[str] = []
    checks: dict = {}
    name = getattr(inner, "name", "target")

    if name == "cube":
        ramp = cube_gray_ramp(inner)
        checks["gray_ramp"] = ramp
        luma = ramp["luma"]
        if any(b - a < -1e-4 for a, b in zip(luma, luma[1:])):
            warnings.append(f"cube gray ramp is not monotonic: luma={luma}")
        # README 自检 1：0.18 压到 <0.05 或 0.50 处阶跃过大 → 可能是技术还原
        # LUT。实测高反差风格 cube（Snapseed Velvia 等）也会命中，因此降为提示。
        if luma[1] < 0.05:
            notes.append(
                f"cube maps gray 0.18 -> luma {luma[1]:.4f} (<0.05); if this cube "
                "is a camera Log (S-Log/F-Log/V-Log) restore LUT rather than a "
                "finished look, do not train it directly — export paired ST/target "
                "16-bit TIFFs instead")
        if ramp["max_step"] >= 0.60:
            notes.append(
                f"cube gray ramp jumps by {ramp['max_step']:.3f} between adjacent "
                "samples; if the source is a Log restore LUT check the input space, "
                "otherwise this is just very high contrast")
        if luma[0] > 0.25:
            notes.append(f"cube maps black to luma {luma[0]:.3f} (lifted black)")
        if luma[-1] < 0.60:
            notes.append(f"cube maps white to luma {luma[-1]:.3f} (white crushed)")
        if not (np.allclose(inner.domain_min, 0.0) and np.allclose(inner.domain_max, 1.0)):
            warnings.append(f"cube domain {inner.domain_min.tolist()}..{inner.domain_max.tolist()} "
                            "is rescaled to 0..1")
        checks["input_space"] = getattr(inner, "input_space", None)
        checks["edit_base"] = bool(getattr(inner, "edit_base", False))
    elif hasattr(inner, "profile"):
        prof = inner.profile
        own = is_a7c_profile(prof)
        base_prof = getattr(inner, "base_profile", None)
        base_own = None if base_prof is None else is_a7c_profile(base_prof)
        cross = bool(not own and (prof.unique_camera_model or prof.make or prof.model))
        checks.update(
            unique_camera_model=prof.unique_camera_model,
            make=prof.make,
            model=prof.model,
            is_a7c=bool(own),
            cross_camera=cross,
            dcp_base=("raw" if hasattr(inner, "white") else "edit"),
            tone=getattr(inner, "tone", None),
            kelvin=float(getattr(inner, "kelvin", 5200.0)),
            baseline_exposure_offset=float(prof.baseline_exposure_offset),
            has_color_matrix=prof.color_matrix is not None,
            base_dcp=None if getattr(inner, "base_dcp", None) is None
            else str(inner.base_dcp),
            base_dcp_is_a7c=base_own,
        )
        if cross:
            label = prof.unique_camera_model or f"{prof.make} {prof.model}".strip() or prof.name
            if hasattr(inner, "white") and base_prof is None:
                warnings.append(
                    f"cross-camera DCP ({label}) on the raw base: our camera RGB is "
                    "fed as if it were the target camera's ProPhoto space; pair it "
                    "with --base-dcp <A7C Standard.dcp> to share one linear scene space")
            elif base_prof is not None and base_own is False:
                warnings.append(
                    f"--base-dcp {getattr(inner, 'base_dcp', '')} does not report "
                    "ILCE-7C; the base colour matrix may still be cross-camera")
        if getattr(inner, "white", None) is not None and getattr(inner, "tone", None) != "full":
            warnings.append("raw DCP target requires tone='full' (docs/30-色彩与训练/31 E4)")
    return dict(kind=name, ok=not warnings, warnings=warnings, notes=notes, checks=checks)
