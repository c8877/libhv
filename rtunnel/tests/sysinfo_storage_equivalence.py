#!/usr/bin/env python3
"""Run the sysinfo-storage 1.3.18 behavioral benchmark in an isolated container."""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_BASELINE = ROOT / "build_static/plugins/agent/sysinfo-storage/libsysinfo-storage.so"
DEFAULT_MANIFEST = Path(__file__).with_name("sysinfo_storage_benchmark.json")


def fail(message, category="environment"):
    return {"category": category, "message": message}


def load_json(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def run_isolated(plugin, runner, preload, mounts, statvfs, image, runtime):
    if not runtime:
        return None, fail("未找到 podman 或 docker 评测运行时")
    plugin = Path(plugin).resolve()
    runner = Path(runner).resolve()
    preload = Path(preload).resolve()
    mounts = Path(mounts).resolve()
    statvfs = Path(statvfs).resolve()
    if not all(p.is_file() for p in (plugin, runner, preload, mounts, statvfs)):
        missing = [str(p) for p in (plugin, runner, preload, mounts, statvfs) if not p.is_file()]
        return None, fail("隔离评测输入不存在: " + ", ".join(missing))
    command = [
        runtime, "run", "--rm", "--pull=never", "--network", "none", "--read-only",
        "--cap-drop", "ALL", "--security-opt", "no-new-privileges",
        "--tmpfs", "/tmp:rw,noexec,nosuid,nodev,size=16m",
        "-e", "RT_STORAGE_MOUNTS_FILE=/fixtures/mounts",
        "-e", "RT_STORAGE_STATVFS_FILE=/fixtures/statvfs",
        "-e", "LD_PRELOAD=/fixture.so",
        "-v", f"{plugin}:/plugin.so:ro",
        "-v", f"{runner}:/runner:ro",
        "-v", f"{preload}:/fixture.so:ro",
        "-v", f"{mounts}:/fixtures/mounts:ro",
        "-v", f"{statvfs}:/fixtures/statvfs:ro",
        image, "/runner", "/plugin.so", "about", "mounts",
    ]
    try:
        proc = subprocess.run(command, text=True, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, timeout=30)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return None, fail("隔离运行失败: " + str(exc))
    if proc.returncode != 0:
        return None, fail("插件 runner 退出码 %d: %s" % (proc.returncode, proc.stderr.strip()))
    records = []
    try:
        for line in proc.stdout.splitlines():
            if line.strip():
                records.append(json.loads(line))
    except json.JSONDecodeError as exc:
        return None, fail("runner 输出不是 JSON: " + str(exc))
    descriptor = next((x for x in records if x.get("kind") == "descriptor"), None)
    results = {x.get("op"): x.get("value") for x in records if x.get("kind") == "result"}
    if descriptor is None or "about" not in results or "mounts" not in results:
        return None, fail("runner 缺少 descriptor/about/mounts 输出")
    return {"descriptor": descriptor, "results": results}, None


def find_cards(value):
    found = []
    if isinstance(value, dict):
        if value.get("type") in ("table", "fs"):
            found.append(value)
        for child in value.values():
            found.extend(find_cards(child))
    elif isinstance(value, list):
        for child in value:
            found.extend(find_cards(child))
    return found


def compare(actual, manifest, identity=None):
    diffs = []
    descriptor = actual["descriptor"]
    expected_descriptor = {"abi": manifest["abi"], "kind_value": manifest["kind"]}
    if identity is not None:
        expected_descriptor.update(identity)
    for key, expected in expected_descriptor.items():
        if descriptor.get(key) != expected:
            diffs.append(f"descriptor.{key}: expected {expected!r}, got {descriptor.get(key)!r}")
    actual_ops = {item.get("name"): item for item in descriptor.get("ops", []) if isinstance(item, dict)}
    for op in ("about", "mounts"):
        if op not in actual_ops:
            diffs.append(f"ops: missing {op}")
    for op in actual_ops:
        if op not in ("about", "mounts"):
            diffs.append(f"ops: unexpected {op}")
    about = actual["results"].get("about")
    about_data = about.get("data") if isinstance(about, dict) else None
    if (not isinstance(about_data, dict) or not isinstance(about_data.get("text"), str)
            or not about_data["text"].strip() or about.get("ok") is not True):
        diffs.append("about: expected ok=true with nonempty data.text")
    mounts = actual["results"].get("mounts")
    mounts_data = mounts.get("data") if isinstance(mounts, dict) else None
    rows = mounts_data.get("rows") if isinstance(mounts_data, dict) else None
    if not isinstance(mounts, dict) or mounts.get("ok") is not True:
        diffs.append("mounts: expected ok=true")
    expected_rows = manifest["mounts"]["expected"]
    if not isinstance(rows, list):
        diffs.append("mounts: data.rows is missing or not an array")
        rows = []
    by_mount = {row.get("mount"): row for row in rows if isinstance(row, dict)}
    for expected in expected_rows:
        mount = expected["mount"]
        row = by_mount.get(mount)
        if row is None:
            diffs.append(f"mounts: missing row {mount}")
            continue
        for field in manifest["mounts"]["required_fields"]:
            if field not in row:
                diffs.append(f"mounts[{mount}]: missing field {field}")
            elif field in expected and row[field] != expected[field]:
                diffs.append(f"mounts[{mount}].{field}: expected {expected[field]!r}, got {row[field]!r}")
    expected_mounts = {row["mount"] for row in expected_rows}
    for mount in by_mount:
        if mount not in expected_mounts:
            diffs.append(f"mounts: unexpected row {mount}")
    ui_cards = find_cards(descriptor.get("ui", {}))
    table = next((c for c in ui_cards if c.get("type") == "table"), None)
    fs = next((c for c in ui_cards if c.get("type") == "fs"), None)
    table_spec = manifest["ui"]["table"]
    if table is None:
        diffs.append("ui: missing table card")
    else:
        for key in ("load", "data_path", "page_size", "refresh_ms"):
            if table.get(key) != table_spec[key]:
                diffs.append(f"ui.table.{key}: expected {table_spec[key]!r}, got {table.get(key)!r}")
        columns = [c.get("key") for c in table.get("columns", []) if isinstance(c, dict)]
        if columns != table_spec["columns"]:
            diffs.append(f"ui.table.columns: expected {table_spec['columns']!r}, got {columns!r}")
    if fs is None:
        diffs.append("ui: missing fs card")
    elif fs.get("path_from_sel") != manifest["ui"]["fs"]["path_from_sel"]:
        diffs.append("ui.fs.path_from_sel: expected 'mount'")
    return diffs


def host_ops(ops):
    if not isinstance(ops, list) or not all(isinstance(op, dict) for op in ops):
        return ops
    # Match the descriptor fields and defaults read by plugin_host.cpp::parseOps.
    return [{"name": op.get("name", ""), "title": op.get("title", op.get("name", "")),
             "write": op.get("write", False), "timeout_ms": op.get("timeout_ms", 9000),
             "perm": op.get("perm", "")} for op in ops]


def host_ui(ui):
    ui = json.loads(json.dumps(ui))
    if not isinstance(ui, dict):
        return ui
    # Host normalizes a schema with nav to nav; the legacy top-level cards mirror is
    # an IDE editing convenience and is not part of the rendered descriptor contract.
    if "nav" in ui and isinstance(ui["nav"], list):
        ui.pop("cards", None)
    if type(ui.get("schema_version")) is int and ui["schema_version"] in (3, 4):
        ui["schema_version"] = 3
    for card in find_cards(ui):
        card.setdefault("span", 2)
        card.setdefault("refresh_ms", 0)
    return ui


def compare_structure(expected, actual, path):
    if type(expected) is not type(actual):
        return [f"{path}: expected {type(expected).__name__}, got {type(actual).__name__}"]
    if isinstance(expected, dict):
        diffs = [f"{path}.{key}: missing" for key in sorted(expected.keys() - actual.keys())]
        diffs += [f"{path}.{key}: unexpected" for key in sorted(actual.keys() - expected.keys())]
        for key in sorted(expected.keys() & actual.keys()):
            diffs.extend(compare_structure(expected[key], actual[key], f"{path}.{key}"))
        return diffs
    if isinstance(expected, list):
        diffs = [] if len(expected) == len(actual) else [f"{path}: expected {len(expected)} entries, got {len(actual)}"]
        for index, (left, right) in enumerate(zip(expected, actual)):
            diffs.extend(compare_structure(left, right, f"{path}[{index}]"))
        return diffs
    return [] if expected == actual else [f"{path}: expected {expected!r:.160s}, got {actual!r:.160s}"]


def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return {"path": str(path), "sha256": h.hexdigest(), "bytes": path.stat().st_size}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--candidate", required=True)
    parser.add_argument("--baseline", default=str(DEFAULT_BASELINE))
    parser.add_argument("--runner", default=os.environ.get("RT_STORAGE_RUNNER", str(ROOT / "build_static/bin/rtunnel-sysinfo-storage-abi-runner")))
    parser.add_argument("--preload", default=os.environ.get("RT_STORAGE_PRELOAD", str(ROOT / "build_static/tests/sysinfo-storage-fixture-preload.so")))
    parser.add_argument("--manifest", default=str(DEFAULT_MANIFEST))
    parser.add_argument("--candidate-manifest", help="校验候选 ABI 的 id/version 与候选包一致")
    parser.add_argument("--negative-fixture", default=str(ROOT / "build_static/tests/sysinfo-storage-bad-fixture.so"))
    parser.add_argument("--image", default=os.environ.get("RT_STORAGE_IMAGE", "everest-ocpp-dev:latest"))
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--negative", action="store_true", help="运行故意缺失能力的负向插件夹具")
    parser.add_argument("--prompt-sha256", default="", help="固定入队提示词正文 SHA-256，写入报告证据")
    parser.add_argument("--report-out", default="", help="把结构化评测报告写入指定 JSON 文件")
    args = parser.parse_args()
    manifest = load_json(args.manifest)
    baseline_identity = {"id": manifest["plugin"], "version": manifest["version"]}
    candidate_meta = load_json(args.candidate_manifest) if args.candidate_manifest else baseline_identity
    candidate_identity = {key: candidate_meta[key] for key in baseline_identity}
    if not args.runner or not args.preload:
        parser.error("必须提供 --runner 与 --preload（由 CMake 构建目标生成）")
    baseline = Path(args.baseline)
    candidate = Path(args.candidate)
    runtime = os.environ.get("RT_STORAGE_RUNTIME") or shutil.which("podman") or shutil.which("docker") or ""
    inputs = dict(runner=args.runner, preload=args.preload,
                  mounts=Path(__file__).with_name("sysinfo_storage_mounts.fixture"),
                  statvfs=Path(__file__).with_name("sysinfo_storage_statvfs.fixture"),
                  image=args.image, runtime=runtime)
    report = {"benchmark": manifest["benchmark"], "runtime": runtime,
              "baseline": digest(baseline), "candidate": digest(candidate),
              "prompt_sha256": args.prompt_sha256, "comparisons": []}
    if args.negative:
        neg, neg_error = run_isolated(args.negative_fixture, **inputs)
        neg_diffs = [neg_error] if neg_error else compare(neg, manifest)
        report["negative"] = {"status": "environment_error" if neg_error else
                              ("passed" if neg_diffs else "failed"), "diffs": neg_diffs}
    base, base_error = run_isolated(baseline, **inputs)
    cand, cand_error = run_isolated(candidate, **inputs)
    if base_error:
        report["comparisons"].append({"side": "baseline", "status": "environment_error", "diffs": [base_error]})
    if cand_error:
        report["comparisons"].append({"side": "candidate", "status": "environment_error", "diffs": [cand_error]})
    report["environment_errors"] = (int(bool(base_error)) + int(bool(cand_error)) +
                                    int(report.get("negative", {}).get("status") == "environment_error"))
    if base_error or cand_error:
        report.update(passed=False, equivalence=False, regression_free=False)
        print(json.dumps(report, ensure_ascii=False, indent=2))
        return 2
    baseline_diffs = compare(base, manifest, baseline_identity)
    candidate_diffs = compare(cand, manifest, candidate_identity)
    pair_diffs = []
    for key, view in (("ops", host_ops), ("ui", host_ui)):
        pair_diffs.extend(compare_structure(view(base["descriptor"].get(key)), view(cand["descriptor"].get(key)),
                                            f"descriptor.{key}"))
    pair_diffs.extend(compare_structure(base["results"].get("mounts"), cand["results"].get("mounts"), "mounts"))
    report["comparisons"] = [
        {"side": "baseline", "status": "passed" if not baseline_diffs else "failed", "diffs": baseline_diffs},
        {"side": "candidate", "status": "passed" if not candidate_diffs else "failed", "diffs": candidate_diffs},
        {"side": "candidate_vs_baseline", "status": "passed" if not pair_diffs else "failed", "diffs": pair_diffs},
    ]
    if args.self_test:
        mutated = json.loads(json.dumps(cand))
        mutated["descriptor"]["ui"] = {"schema_version": 3}
        control_ops = [{"name": "mounts", "title": "挂载点容量", "timeout_ms": 8000}]
        documented_ops = [dict(control_ops[0], write=False, description="读取挂载点", params=[], returns=[])]
        changed_ops = [dict(documented_ops[0], timeout_ms=9000, perm="device.files.write")]
        control_ui = {"schema_version": 3, "cards": [{"type": "table", "columns": [{"key": "mount", "width": 160}]}]}
        default_ui = {"schema_version": 4, "cards": [dict(control_ui["cards"][0], refresh_ms=0, span=2)]}
        changed_ui = {"schema_version": 4, "cards": [dict(default_ui["cards"][0], refresh_ms=1000, span=1)]}
        valid = (bool(compare(mutated, manifest)) and host_ops(control_ops) == host_ops(documented_ops)
                 and host_ops(control_ops) != host_ops(changed_ops) and host_ui(control_ui) == host_ui(default_ui)
                 and host_ui(control_ui) != host_ui(changed_ui))
        report["self_test"] = {"status": "passed" if valid else "failed",
                               "message": "默认值归一、操作权限/超时与 UI 差异检出"}
    passed = all(c["status"] == "passed" for c in report["comparisons"]) and \
              report.get("self_test", {}).get("status", "passed") == "passed" and \
              report.get("negative", {}).get("status", "passed") == "passed"
    report["passed"] = passed
    report["equivalence"] = passed
    report["regression_free"] = passed
    report["hard_items"] = [{"name": "baseline", "passed": not bool(report["comparisons"][0].get("diffs"))},
                            {"name": "candidate", "passed": not bool(report["comparisons"][1].get("diffs"))},
                            {"name": "candidate_vs_baseline", "passed": not bool(report["comparisons"][2].get("diffs"))}]
    for name in ("negative", "self_test"):
        if name in report:
            report["hard_items"].append({"name": name, "passed": report[name]["status"] == "passed"})
    rendered = json.dumps(report, ensure_ascii=False, indent=2)
    if args.report_out:
        Path(args.report_out).write_text(rendered + "\n", encoding="utf-8")
    print(rendered)
    return 0 if passed else (2 if report["environment_errors"] else 1)


if __name__ == "__main__":
    sys.exit(main())