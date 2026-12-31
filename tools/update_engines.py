#!/usr/bin/env python3
"""Read, validate, and populate tools/engines.json from built engine release ZIPs."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import re
import shlex
import subprocess
import sys
import tempfile
import zipfile

DEFAULT_CONFIG = pathlib.Path(__file__).resolve().parent / "engines.json"

REQUIRED_EVAL_FILES = {
    "nikque": ("eval.dat",),
    "newedax": ("eval.dat", "eval.dat.tilt", "eval.dat.nn", "eval.dat.nnlo", "eval.dat.mpc"),
}
NEWEDAX_MORE_KEYS = ("tilt", "nn", "nnlo", "mpc")

HEX40_RE = re.compile(r"^[0-9a-f]{40}$")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")


def sha256_file(path: pathlib.Path) -> tuple[str, int]:
    h = hashlib.sha256()
    total = 0
    with path.open("rb") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
            total += len(chunk)
    return h.hexdigest(), total


def sha256_zip_member(zf: zipfile.ZipFile, member: str) -> tuple[str, int]:
    try:
        info = zf.getinfo(member)
    except KeyError as exc:
        raise ValueError(f"{zf.filename} is missing {member}") from exc
    h = hashlib.sha256()
    total = 0
    with zf.open(info, "r") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
            total += len(chunk)
    return h.hexdigest(), total


def resolve_commit(commit: str | None, repo: str | None, label: str) -> str:
    if commit and repo:
        raise ValueError(f"specify either --{label}-commit or --{label}-repo, not both")
    if repo:
        out = subprocess.check_output(
            ["git", "-C", repo, "rev-parse", "HEAD"],
            text=True,
            stderr=subprocess.STDOUT,
        ).strip()
        commit = out
    if not commit:
        raise ValueError(f"--{label}-commit or --{label}-repo is required with --{label}-zip")
    value = commit.strip().lower()
    if not HEX40_RE.match(value):
        raise ValueError(f"{label} commit must be 40 hex characters: {commit!r}")
    return value


def validate_config(data: dict) -> list[str]:
    missing: list[str] = []
    invalid: list[str] = []
    for engine, eval_names in REQUIRED_EVAL_FILES.items():
        entry = data.get(engine)
        if not isinstance(entry, dict):
            missing.append(engine)
            continue
        for key in ("repo", "tag", "zip_name"):
            val = entry.get(key)
            if not isinstance(val, str) or not val.strip():
                missing.append(f"{engine}.{key}")
        commit = entry.get("commit")
        if not isinstance(commit, str) or not commit.strip():
            missing.append(f"{engine}.commit")
        elif not HEX40_RE.match(commit.lower()):
            invalid.append(f"{engine}.commit")
        zsha = entry.get("zip_sha256")
        if not isinstance(zsha, str) or not zsha.strip():
            missing.append(f"{engine}.zip_sha256")
        elif not HEX64_RE.match(zsha.lower()):
            invalid.append(f"{engine}.zip_sha256")
        zsize = entry.get("zip_size")
        if zsize is None or zsize == "":
            missing.append(f"{engine}.zip_size")
        elif not isinstance(zsize, int) or isinstance(zsize, bool) or zsize <= 0:
            invalid.append(f"{engine}.zip_size")
        lsha = entry.get("license_sha256")
        if not isinstance(lsha, str) or not lsha.strip():
            missing.append(f"{engine}.license_sha256")
        elif not HEX64_RE.match(lsha.lower()):
            invalid.append(f"{engine}.license_sha256")
        ev = entry.get("eval")
        if not isinstance(ev, dict):
            missing.append(f"{engine}.eval")
            continue
        for fname in eval_names:
            item = ev.get(fname)
            if not isinstance(item, dict):
                missing.append(f"{engine}.eval.{fname}")
                continue
            fsize = item.get("size")
            if fsize is None or fsize == "":
                missing.append(f"{engine}.eval.{fname}.size")
            elif not isinstance(fsize, int) or isinstance(fsize, bool) or fsize <= 0:
                invalid.append(f"{engine}.eval.{fname}.size")
            fsha = item.get("sha256")
            if not isinstance(fsha, str) or not fsha.strip():
                missing.append(f"{engine}.eval.{fname}.sha256")
            elif not HEX64_RE.match(fsha.lower()):
                invalid.append(f"{engine}.eval.{fname}.sha256")
    errors: list[str] = []
    if missing:
        errors.append(
            "まだ入っていません / not set yet: " + ", ".join(missing)
        )
    if invalid:
        errors.append("形式が正しくありません / invalid format: " + ", ".join(invalid))
    return errors


def load_and_require_valid(config_path: pathlib.Path) -> dict:
    data = json.loads(config_path.read_text(encoding="utf-8"))
    errors = validate_config(data)
    if errors:
        msg = (
            f"{config_path}: エンジンの確定値がまだ入っていません（ビルド後に "
            f"tools/update_engines.py で入れてください）。\n"
            + "\n".join("  - " + e for e in errors)
        )
        print(msg, file=sys.stderr)
        sys.exit(1)
    return data


def update_engine_entry(
    entry: dict,
    engine: str,
    zip_path: pathlib.Path,
    commit: str,
    tag_override: str | None,
) -> None:
    if tag_override:
        entry["tag"] = tag_override.strip()
    tag = entry.get("tag", "").strip()
    if not tag:
        raise ValueError(f"{engine}.tag is empty")
    ver = tag[1:] if tag.startswith("v") else tag
    expected_re = re.compile(r"^edax-" + re.escape(ver) + r"(?:-\d+)?\.zip$")
    if not expected_re.match(zip_path.name):
        raise ValueError(f"{zip_path.name} does not match tag {tag}")

    zsha, zsize = sha256_file(zip_path)
    eval_out: dict[str, dict[str, object]] = {}
    with zipfile.ZipFile(zip_path, "r") as zf:
        for fname in REQUIRED_EVAL_FILES[engine]:
            fsha, fsize = sha256_zip_member(zf, f"bin/data/{fname}")
            eval_out[fname] = {"size": fsize, "sha256": fsha}
        lsha, _ = sha256_zip_member(zf, "LICENSE")

    entry["zip_name"] = zip_path.name
    entry["commit"] = commit
    entry["zip_sha256"] = zsha
    entry["zip_size"] = zsize
    entry["eval"] = eval_out
    entry["license_sha256"] = lsha


def write_json_atomic(path: pathlib.Path, data: dict) -> None:
    text = json.dumps(data, indent=2, ensure_ascii=False) + "\n"
    fd, tmp_name = tempfile.mkstemp(prefix=path.name + ".tmp.", dir=str(path.parent))
    tmp_path = pathlib.Path(tmp_name)
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp_path, path)
    except Exception:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise


def print_shell_exports(data: dict) -> None:
    nk = data["nikque"]
    ne = data["newedax"]
    more_sizes = " ".join(f"{k}:{ne['eval'][f'eval.dat.{k}']['size']}" for k in NEWEDAX_MORE_KEYS)
    pairs = [
        ("NIKQUE_REPO", nk["repo"]),
        ("NIKQUE_TAG", nk["tag"]),
        ("NIKQUE_ZIP_NAME", nk["zip_name"]),
        ("NIKQUE_SHA", nk["zip_sha256"].lower()),
        ("NIKQUE_SIZE", str(nk["zip_size"])),
        ("NIKQUE_COMMIT", nk["commit"].lower()),
        ("NIKQUE_EVAL", str(nk["eval"]["eval.dat"]["size"])),
        ("NIKQUE_WEIGHT_SHA", nk["eval"]["eval.dat"]["sha256"].lower()),
        ("NIKQUE_LICENSE_SHA", nk["license_sha256"].lower()),
        ("NEWEDAX_REPO", ne["repo"]),
        ("NEWEDAX_TAG", ne["tag"]),
        ("NEWEDAX_ZIP_NAME", ne["zip_name"]),
        ("NEWEDAX_SHA", ne["zip_sha256"].lower()),
        ("NEWEDAX_SIZE", str(ne["zip_size"])),
        ("NEWEDAX_COMMIT", ne["commit"].lower()),
        ("NEWEDAX_EVAL", str(ne["eval"]["eval.dat"]["size"])),
        ("NEWEDAX_WEIGHT_SHA", ne["eval"]["eval.dat"]["sha256"].lower()),
        ("NEWEDAX_TILT_SHA", ne["eval"]["eval.dat.tilt"]["sha256"].lower()),
        ("NEWEDAX_NN_SHA", ne["eval"]["eval.dat.nn"]["sha256"].lower()),
        ("NEWEDAX_NNLO_SHA", ne["eval"]["eval.dat.nnlo"]["sha256"].lower()),
        ("NEWEDAX_MPC_SHA", ne["eval"]["eval.dat.mpc"]["sha256"].lower()),
        ("NEWEDAX_LICENSE_SHA", ne["license_sha256"].lower()),
        ("NEWEDAX_MORE", " ".join(NEWEDAX_MORE_KEYS)),
        ("NEWEDAX_MORE_SIZES", more_sizes),
    ]
    for k, v in pairs:
        print(f"{k}={shlex.quote(v)}")


def write_github_output(data: dict, target: str) -> None:
    nk = data["nikque"]
    ne = data["newedax"]
    lines = [
        f"nikque_repo={nk['repo']}",
        f"nikque_tag={nk['tag']}",
        f"nikque_zip={nk['zip_name']}",
        f"nikque_commit={nk['commit'].lower()}",
        f"newedax_repo={ne['repo']}",
        f"newedax_tag={ne['tag']}",
        f"newedax_zip={ne['zip_name']}",
        f"newedax_commit={ne['commit'].lower()}",
    ]
    text = "\n".join(lines) + "\n"
    if target == "-":
        sys.stdout.write(text)
    else:
        with open(target, "a", encoding="utf-8", newline="\n") as f:
            f.write(text)


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description="Validate or populate tools/engines.json from engine release ZIPs.")
    p.add_argument("--config", type=pathlib.Path, default=DEFAULT_CONFIG, help="path to engines.json")
    p.add_argument("--check", action="store_true", help="verify all values in engines.json are populated")
    p.add_argument("--export-sh", action="store_true", help="validate and print shell variable assignments")
    p.add_argument(
        "--github-output",
        nargs="?",
        const="",
        default=None,
        help="validate and write outputs to $GITHUB_OUTPUT (or given file, or '-' for stdout)",
    )
    p.add_argument("--nikque-zip", type=pathlib.Path, help="path to edax-4.5.5-nikque.<n>.zip")
    p.add_argument("--nikque-commit", help="40-char git commit of nikque tag")
    p.add_argument("--nikque-repo", help="git worktree of nikque tag (reads HEAD commit)")
    p.add_argument("--nikque-tag", help="override nikque tag name")
    p.add_argument("--newedax-zip", type=pathlib.Path, help="path to edax-4.5.5-heath.<n>-64.zip")
    p.add_argument("--newedax-commit", help="40-char git commit of newedax/Heath tag")
    p.add_argument("--newedax-repo", help="git worktree of newedax/Heath tag (reads HEAD commit)")
    p.add_argument("--newedax-tag", help="override newedax/Heath tag name")
    args = p.parse_args(argv)

    if args.check:
        load_and_require_valid(args.config)
        return 0
    if args.export_sh:
        data = load_and_require_valid(args.config)
        print_shell_exports(data)
        return 0
    if args.github_output is not None:
        data = load_and_require_valid(args.config)
        target = args.github_output or os.environ.get("GITHUB_OUTPUT", "")
        if not target:
            print("GITHUB_OUTPUT is not set", file=sys.stderr)
            return 1
        write_github_output(data, target)
        return 0

    if not args.nikque_zip and not args.newedax_zip:
        p.error("give --nikque-zip / --newedax-zip to update, or --check / --export-sh / --github-output")

    data = json.loads(args.config.read_text(encoding="utf-8"))
    if args.nikque_zip:
        commit = resolve_commit(args.nikque_commit, args.nikque_repo, "nikque")
        update_engine_entry(data["nikque"], "nikque", args.nikque_zip, commit, args.nikque_tag)
    if args.newedax_zip:
        commit = resolve_commit(args.newedax_commit, args.newedax_repo, "newedax")
        update_engine_entry(data["newedax"], "newedax", args.newedax_zip, commit, args.newedax_tag)

    write_json_atomic(args.config, data)
    print(f"updated {args.config}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
