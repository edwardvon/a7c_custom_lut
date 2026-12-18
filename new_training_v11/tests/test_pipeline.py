"""Fast unit checks for the parts that must not drift: grid codec and split rules."""
import numpy as np
import pytest

import fit_target as FT
import calibrate_a7c as CAL  # imported after FT so tools/look is on sys.path
from pipeline import manifest as MAN
from pipeline import replay as R
from pipeline import wb_poly as W
from pipeline import meta_gate as MG
from pipeline.grid_perm import PERMUTATION
from pipeline.split import split_groups


def test_grid_permutation_is_bijection():
    assert len(PERMUTATION) == 405
    assert sorted(PERMUTATION) == list(range(405))


def test_grid_pack_roundtrip_and_physical_layout():
    grid = np.random.default_rng(0).integers(-64, 64, (405, 3))
    words = R.pack_grid(grid)
    assert len(words) == 405
    assert np.array_equal(R.unpack_grid(words), grid)
    # logical node i is stored at word PERMUTATION[i]
    for i in (0, 1, 40, 404):
        word = words[PERMUTATION[i]]
        values = ((word >> 16) & 0x7F, (word >> 8) & 0x7F, word & 0x7F)
        assert values == tuple(int(v) & 0x7F for v in grid[i])


def test_grid_pack_rejects_signed7_overflow():
    bad = np.zeros((405, 3), np.int64)
    bad[7, 1] = -65
    with pytest.raises(ValueError):
        R.pack_grid(bad)


def test_split_groups_keeps_scenes_whole():
    groups = np.repeat(["a", "b", "c", "d", "e"], 10)
    splits = split_groups(groups, seed=0)
    seen = []
    for name in ("train", "dev", "test"):
        assert len(splits[name]) > 0
        labels = sorted(set(groups[splits[name]]))
        assert len(labels) == len(set(labels))
        seen += labels
    assert sorted(seen) == ["a", "b", "c", "d", "e"]


def test_split_groups_refuses_too_few_scenes():
    with pytest.raises(SystemExit):
        split_groups(np.repeat(["a", "b"], 10))


def test_design_is_vandermonde():
    row = W.design(0.5, 2)
    assert row.shape == (1, 3)
    assert np.allclose(row, [[1.0, 0.5, 0.25]])


def test_entry_roundtrip_returns_fitted_parameters():
    """Encode -> independent decode must return every fitted field unchanged."""
    rng = np.random.default_rng(7)
    matrix = rng.integers(-4096, 4097, 9).tolist()
    coef = rng.integers(-256, 256, 4).tolist() + rng.integers(0, 256, 4).tolist()
    gamma = np.sort(rng.integers(0, 1024, 96)).tolist()
    grid = rng.integers(-64, 64, (405, 3))
    recipe = R.build_recipe(matrix_q10=matrix, coef8=coef, gamma96=gamma, grid=grid,
                            look_id="unit", name="unit test")
    entry, _ = R.encode_entry(recipe)
    assert len(entry) == R.ENTRY_SIZE
    decoded = R.decode_entry(entry)
    assert decoded["matrix"] == matrix
    assert decoded["coef"] == coef
    assert decoded["gamma96"] == gamma
    assert np.array_equal(decoded["grid"], grid)


def test_v2_entry_roundtrip_rebuilds_model_coef():
    """v2: base + rot_model(reference_t) must equal the fitted model coef8."""
    rng = np.random.default_rng(11)
    matrix = rng.integers(-4096, 4097, 9).tolist()
    coef = rng.integers(-200, 120, 4).tolist() + rng.integers(60, 200, 4).tolist()
    gamma = np.sort(rng.integers(0, 1024, 96)).tolist()
    grid = rng.integers(-64, 64, (405, 3))
    calib = CAL.load_calibration()
    reference_t = list(calib["reference_t"])
    base = [c - t for c, t in zip(coef, CAL.rot_model(reference_t))]
    coef24 = base + list(calib["delta1"]) + list(calib["delta2"])
    recipe = R.build_recipe(matrix_q10=matrix, coef8=coef, gamma96=gamma, grid=grid,
                            look_id="unit-v2", name="unit v2", coef24=coef24)
    assert recipe["schema"] == R.SCHEMA_V2 and "coef" not in recipe
    entry, _ = R.encode_entry(recipe)
    assert len(entry) == R.ENTRY_SIZE_V2
    decoded = R.decode_entry(entry)
    assert decoded["coef24"] == coef24
    assert [b + r for b, r in zip(decoded["coef24"][:8],
                                  CAL.rot_model(reference_t))] == coef


def test_protect_directory_expands_and_never_trains(tmp_path):
    scene = tmp_path / "scene"
    scene.mkdir()
    for name in ("b.ARW", "a.arw", "notes.txt"):
        (scene / name).write_bytes(b"x")
    explicit = tmp_path / "c.ARW"
    explicit.write_bytes(b"x")

    expanded = FT._expand_paths([str(scene), str(explicit)])
    assert [p.name for p in expanded] == ["a.arw", "b.ARW", "c.ARW"]

    protect = {p.resolve() for p in expanded}
    assert FT._is_protected(str(scene / "a.arw"), protect)
    assert not FT._is_protected(str(scene / "notes.txt"), protect)


def test_manifest_carries_provenance_and_hashes(tmp_path):
    payload = tmp_path / "input.bin"
    payload.write_bytes(b"provenance")
    assert len(MAN.sha256_file(payload)) == 64

    class Pack:
        source = "unit"
        matrix_q10 = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024]
        gamma96 = [0] * 96
        edit_version = "test"
        edit_sha = "0" * 64

        @staticmethod
        def hash():
            return "0" * 64

    fit = dict(coef8=[0] * 8, fit_rms=0.0, grid=np.zeros((405, 3), np.int64),
               grid_range=[0, 0], best_lam=0.0, grid_model="nonlinear",
               chosen="unit", tune={}, alternatives=[])
    provenance = dict(git=MAN.git_state(), inputs={str(payload): MAN.sha256_file(payload)})
    built = MAN.build_manifest(style="Standard", pack=Pack(), target={}, recipe={},
                               data={}, frames=[], fit=fit, metrics={}, replay={},
                               provenance=provenance)
    assert built["provenance"]["inputs"][str(payload)] == MAN.sha256_file(payload)
    assert "commit" in built["provenance"]["git"]


def test_auto_scene_map_folds_exposure_brackets():
    """F1: 同场景不同曝光必须折叠到同一组，独立场景各自成组（防场景泄漏）。"""
    import fit_18
    from pathlib import Path

    arws = [Path("iso100.arw"), Path("iso200.arw"), Path("iso6400.arw"),
            Path("iso100_lowlight.arw"), Path("iso6400_lowlight.arw"),
            Path("DSC09288.ARW"), Path("DSC09316.ARW")]
    mapping = fit_18.auto_scene_map(arws)
    assert mapping["iso100.arw"] == mapping["iso200.arw"] == mapping["iso6400.arw"] == "studio"
    assert mapping["iso100_lowlight.arw"] == mapping["iso6400_lowlight.arw"] == "lowlight"
    assert len({mapping["DSC09288.ARW"], mapping["DSC09316.ARW"]}) == 2


def test_project_row_band_uses_q10_units():
    """F5: 行和在 band 内不得被改动；超界才按 q10 比例缩放到边界。"""
    import fit_target as FT

    stock = np.array([1177, -211, 91, -54, 1267, -159, 72, -232, 1216], np.int64)
    p = FT._project_row_band(stock, (900, 1215))
    assert p.reshape(-1).tolist() == stock.tolist()  # 行和 [1057, 1054, 1056] 本就在带内

    hi = np.array([1400, -232, 107, -56, 1444, -173, 80, -258, 1393], np.int64)
    q = FT._project_row_band(hi, (900, 1215)).reshape(3, 3).sum(1)
    assert q.tolist() == [1215, 1215, 1215]

    lo = stock * 2 // 3
    r = FT._project_row_band(lo, (900, 1215)).reshape(3, 3).sum(1)
    assert r.tolist() == [900, 900, 900]


def test_raw_dcp_rejects_color_only_tone():
    """F3: raw 基座没有前置 tone mapping，color-only 会压死中性轴，必须拒绝。"""
    from pipeline import targets as T

    with pytest.raises(ValueError, match="raw DCP base"):
        T.RawDcpTarget(T.LinearBase(None), "missing.dcp", tone="color-only")
    with pytest.raises(ValueError, match="dcp_base='raw'"):
        T.make_target(dcp_path="missing.dcp", dcp_base="raw", dcp_tone="color-only")


def test_tune_score_reports_de00_and_de76():
    """F8: lam 选择与验收统一到 ΔE00，同时保留 ΔE76 参考字段。"""
    from pipeline import fit as PF

    rng = np.random.default_rng(0)
    pre = rng.random((48, 3))
    zeros = np.zeros((405, 3), np.int64)
    tune = np.arange(len(pre))
    res = PF._tune_score(zeros, pre, pre, tune, "linear")
    assert set(res) == {"score", "de00_mean", "de00_p95", "de76_mean", "de76_p95"}
    assert res["de00_mean"] < 1e-6 and res["de76_mean"] < 1e-6
    assert res["score"] < 1e-6


def test_cube_base_for_src18_fuji_stays_linear():
    """F6: src18-fuji 9-16 吃 display sRGB 但基座是线性+白点锚点，auto 不能选 edit。"""
    import look_layout as LL

    for slot in range(9, 17):
        assert LL.cube_base_for("src18-fuji", slot) == "linear"
    # v11 的 cube-gr4 仍按作者域把 9-16 映射到 Edit 渲染
    assert LL.cube_base_for("cube-gr4", 13) == "edit"
    assert LL.cube_base_for("cube-gr4", 1) == "linear"


def test_polish_diag_uses_same_domain_as_objective():
    """F2: polish 诊断 before/after 与优化目标同域、含冻结网格，量级不能虚高。"""
    import edit_truth as ET
    from pipeline import jointfit as JF

    rng = np.random.default_rng(3)
    lin = rng.random((200, 3)) * 0.35 * ET.FULL14
    lin[0] = [0.02 * ET.FULL14] * 3
    matrix = np.array([1024, 0, 0, 0, 1024, 0, 0, 0, 1024], np.float64)
    gamma = np.rint(np.interp(ET.gamma_axis(), [0.0, 1.0], [0.0, 1023.0])).astype(int)
    coef = np.array([0, 0, 0, 0, 128, 128, 128, 128], np.int64)
    grid = np.zeros((405, 3), np.int64)
    # 目标 = 与诊断链完全相同的模型输出（零误差），任何虚高/口径错位都会暴露。
    cam = lin / ET.FULL14
    rgb = np.sign(cam) * np.interp(
        np.abs(cam), np.r_[0.0, ET.gamma_axis()],
        np.r_[0.0, np.asarray(gamma, np.float64) / 1023.0])
    pred = JF.G.apply_grid(JF.ET._chroma(
        rgb, np.r_[coef[:4] / 256.0, coef[4:] / 128.0], clip=False), grid, "nonlinear")
    target = np.clip(pred, 0.0, 1.0)
    idx = np.arange(len(lin))
    _, _, _, info = JF.polish_joint(
        lin, target, idx, matrix, gamma, coef, grid, grid_model="nonlinear",
        sample=200, max_nfev=1, fit_matrix=False, fit_coef=False, fit_gamma=True)
    assert info["de00_before"] < 0.05
    assert info["de00_after"] < 0.05


def test_holdout_resolves_and_must_not_overlap_training(tmp_path):
    """F1: 留出集目录展开、none 关闭，且与训练帧重合时必须拒绝。"""
    import fit_18

    (tmp_path / "b.ARW").write_bytes(b"x")
    (tmp_path / "a.arw").write_bytes(b"x")
    (tmp_path / "notes.txt").write_bytes(b"x")
    out = fit_18.resolve_holdout(str(tmp_path))
    assert [p.name for p in out] == ["a.arw", "b.ARW"]
    assert fit_18.resolve_holdout("none") == []
    assert fit_18.resolve_holdout("") == []

    fit_18.check_holdout_disjoint([], out)
    with pytest.raises(SystemExit):
        fit_18.check_holdout_disjoint([out[0]], out)


def test_summarise_holdout_aggregates_protect():
    """F1: protect 回放按帧列出并给出像素加权/帧均值 ΔE00 与标签。"""
    import fit_18

    protect = [
        dict(arw="DSC1.ARW", t=0.1, off_rel=0.01, pixels=100,
             pre_de00=2.0, grid_de00=1.0, grid_de00_p95=2.0),
        dict(arw="DSC2.ARW", t=0.2, off_rel=0.02, pixels=300,
             pre_de00=3.0, grid_de00=4.0, grid_de00_p95=6.0),
    ]
    agg = fit_18.summarise_holdout(protect, {"DSC1.ARW": "sunset"})
    assert agg["frames"][0]["label"] == "sunset"
    assert agg["frames"][1]["label"] is None
    a = agg["aggregate"]
    assert a["n_frames"] == 2 and a["pixels"] == 400
    assert a["pre_de00_mean"] == pytest.approx((100 * 2.0 + 300 * 3.0) / 400)
    assert a["grid_de00_mean"] == pytest.approx((100 * 1.0 + 300 * 4.0) / 400)
    assert a["grid_de00_frame_mean"] == pytest.approx(2.5)
    assert a["grid_de00_frame_max"] == pytest.approx(4.0)
    assert a["grid_de00_p95_mean"] == pytest.approx(4.0)
    assert fit_18.summarise_holdout([]) is None


def _fake_manifest(protect=None):
    slot_metrics = {k: dict(pre={"de00_mean": 1.0}, post={"de00_mean": 0.5},
                            qualify={"passed": True})
                    for k in ("all", "train", "dev", "test")}
    if protect is not None:
        slot_metrics["protect"] = protect
    return dict(
        fit=dict(fit_rms=0.0, best_lam=0.1, grid_model="nonlinear",
                 grid_range=[0, 0]),
        metrics=slot_metrics,
        replay=dict(passed=True, entry_bytes=10, crc32=1))


def test_fit18_summarise_includes_holdout_only_when_present():
    import fit_18

    base = fit_18.summarise(_fake_manifest())
    assert "holdout" not in base
    protect = [dict(arw="DSC9.ARW", t=0.3, off_rel=0.0, pixels=50,
                    pre_de00=2.0, grid_de00=1.5, grid_de00_p95=2.5)]
    out = fit_18.summarise(_fake_manifest(protect), {"DSC9.ARW": "night"})
    assert out["holdout"]["aggregate"]["n_frames"] == 1
    assert out["holdout"]["frames"][0]["label"] == "night"
    assert out["holdout"]["aggregate"]["grid_de00_mean"] == pytest.approx(1.5)


def _meta(name, iso=100, cct=7900, contrast=0, saturation=0,
          lens="E 35mm F2.8 F053", black=(512, 512, 512, 512), saved=False,
          style="Standard", scale=256, k=256):
    return dict(file=name, iso=iso, cct=cct, contrast=contrast, saturation=saturation,
                lens=lens, black=list(black), saved_dev=saved, style=style,
                scale=scale, k=k, dist=0, ca=0, white_level=16383, missing=[],
                wb_mode=1, wb_gains_rggb=None)


def test_meta_gate_groups_and_train_slider_error():
    train = [_meta("a.arw", 100, 7900), _meta("b.arw", 6400, 3300)]
    rep = MG.evaluate_frames(train, "train")
    assert rep["ok"] and rep["by_file"] == {"a.arw": "iso100_daylight",
                                           "b.arw": "iso6400_warm"}
    bad = MG.evaluate_frames([_meta("c.arw", contrast=1)], "train")
    assert not bad["ok"] and any("滑块" in e for e in bad["errors"])


def test_meta_gate_holdout_sliders_grouped_not_failed():
    hold = [_meta("h1.ARW", contrast=-1, lens="Viltrox 50mm F2.0 FE"),
            _meta("h2.ARW", contrast=0)]
    rep = MG.evaluate_frames(hold, "holdout")
    assert rep["ok"]
    assert rep["by_file"]["h1.ARW"] == "c-1_s0_viltrox_50_f2_0_fe"
    assert any("非零" in w for w in rep["warnings"])


def test_meta_gate_rejects_mixed_black_and_saved_edit():
    rep = MG.evaluate_frames([_meta("a.arw", black=(512,) * 4),
                              _meta("b.arw", black=(500,) * 4)], "train")
    assert not rep["ok"] and any("黑电平" in e for e in rep["errors"])
    rep2 = MG.evaluate_frames([_meta("c.arw", saved=True)], "train")
    assert not rep2["ok"] and any("develop settings" in e for e in rep2["errors"])


def test_summarise_holdout_includes_groups():
    import fit_18 as F18
    protect = [
        dict(arw="/x/a.ARW", pixels=10, pre_de00=1.0, grid_de00=0.5,
             grid_de00_p95=0.7, t=0, off_rel=0),
        dict(arw="/x/b.ARW", pixels=30, pre_de00=1.0, grid_de00=1.5,
             grid_de00_p95=2.0, t=0, off_rel=0),
    ]
    rep = F18.summarise_holdout(protect, {"a.ARW": "lbl-a"},
                                {"a.ARW": "g1", "b.ARW": "g2"})
    assert rep["frames"][0]["group"] == "g1"
    assert rep["groups"]["g1"]["grid_de00_mean"] == 0.5
    assert rep["groups"]["g2"]["grid_de00_frame_mean"] == 1.5
