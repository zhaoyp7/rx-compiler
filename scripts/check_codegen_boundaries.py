#!/usr/bin/env python3
"""Developer-only RV32IM boundary checks; artifacts stay under target/tests."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
TARGET = ("--target=riscv32-unknown-elf", "-march=rv32im", "-mabi=ilp32")
REIMU = ROOT / "target/reimu/linux/x86_64/release/reimu"
RUNTIME = ROOT / "runtime/runtime.s"


def command(args, prefix, stdin=None, timeout=120):
    prefix.with_suffix(".command.json").write_text(json.dumps([str(x) for x in args]) + "\n")
    result = subprocess.run(args, input=stdin, text=True, capture_output=True, timeout=timeout)
    prefix.with_suffix(".stdout").write_text(result.stdout)
    prefix.with_suffix(".stderr").write_text(result.stderr)
    if result.returncode:
        raise RuntimeError(f"exit {result.returncode}: {prefix.with_suffix('.stderr')}")
    return result.stdout


def assemble(assembly):
    obj = assembly.with_suffix(".o")
    command(["clang-22", *TARGET, "-c", "-x", "assembler", assembly, "-o", obj],
            assembly.with_name(assembly.stem + "-assembler"))
    return obj


def relocation_ranges(obj):
    """Resolve same-section control-flow relocations before linker relaxation."""
    text = subprocess.check_output([
        "llvm-readobj-22", "--elf-output-style=JSON", "--symbols", "--relocations", obj
    ], text=True)
    info = json.loads(text)[0]
    symbols = {x["Symbol"]["Name"]["Name"]: x["Symbol"] for x in info["Symbols"]}
    counts = {"R_RISCV_BRANCH": 0, "R_RISCV_JAL": 0, "R_RISCV_CALL_PLT": 0}
    largest = 0
    for section in info["Relocations"]:
        for entry in section["Relocs"]:
            reloc = entry["Relocation"]
            kind = reloc["Type"]["Name"]
            symbol = symbols.get(reloc["Symbol"]["Name"])
            if kind not in counts or not symbol or symbol["Section"]["Name"] != ".text":
                continue
            distance = symbol["Value"] + reloc["Addend"] - reloc["Offset"]
            limit = {"R_RISCV_BRANCH": 1 << 12,
                     "R_RISCV_JAL": 1 << 20,
                     "R_RISCV_CALL_PLT": 1 << 31}[kind]
            if not -limit <= distance < limit or distance % 2:
                raise RuntimeError(f"{obj}: {kind} to {reloc['Symbol']['Name']}: {distance}")
            counts[kind] += 1
            largest = max(largest, abs(distance))
    return {"counts": counts, "largest_local_distance": largest}


def compile_rx(source, mode, output):
    command([ROOT / "build/rxc", "--stage", "codegen", source,
             "--regalloc", mode, "-o", output],
            output.with_name(output.stem + "-compiler"))
    return assemble(output)


def run_program(assembly, stdin, expected, prefix, runtime=RUNTIME):
    stdout = prefix.with_suffix(".program.stdout")
    profile = prefix.with_suffix(".profile")
    command([REIMU, "--memory=256M", "--stack=1M", "-f", f"{assembly},{runtime}",
             "-o", stdout, "-p", profile], prefix, stdin)
    actual = stdout.read_text()
    if expected is not None and actual != expected:
        raise RuntimeError(f"unexpected program output: {stdout}")
    if not re.search(r"^Exit code:\s*0\s*$", profile.read_text(), re.M):
        raise RuntimeError(f"nonzero program exit: {profile}")
    return actual


def rename_main(text):
    return text.replace(".globl main\n", ".globl _c10_program_main\n").replace(
        "\nmain:\n", "\n_c10_program_main:\n")


def track_stack(text, tag):
    """Test-only instrumentation at fixed-frame allocation sites; ABI inputs survive."""
    tag = re.sub(r"[^a-zA-Z0-9_]", "_", tag)
    result = []
    count = 0
    previous = ""
    for line in text.splitlines():
        result.append(line)
        if (re.match(r"\s*addi\s+sp,\s*sp,\s*-\d+", line)
                or (re.match(r"\s*add\s+sp,\s*sp,\s*t6\s*$", line)
                    and re.match(r"\s*li\s+t6,\s*-\d+\s*$", previous))):
            label = f".Lc10_{tag}_min_{count}"
            result.extend([
                "  la t6, _c10_min_sp", "  lw t0, 0(t6)",
                f"  bgeu sp, t0, {label}", "  sw sp, 0(t6)", f"{label}:"
            ])
            count += 1
        previous = line
    return "\n".join(result) + "\n"


def stack_peak(assembly, runtime, stdin, expected, prefix):
    instrumented = prefix.with_suffix(".s")
    body = track_stack(rename_main(assembly.read_text()), prefix.name)
    body += """
.data
.p2align 2
.globl _c10_min_sp
_c10_min_sp:
  .word -1
_c10_entry_sp:
  .word 0
.text
.globl main
main:
  addi sp, sp, -16
  sw ra, 12(sp)
  la t6, _c10_entry_sp
  sw sp, 0(t6)
  call _c10_program_main
  la t6, _c10_entry_sp
  lw t0, 0(t6)
  la t6, _c10_min_sp
  lw t1, 0(t6)
  sub a0, t0, t1
  call println_i32
  lw ra, 12(sp)
  addi sp, sp, 16
  li a0, 0
  ret
"""
    instrumented.write_text(body)
    assemble(instrumented)
    actual = run_program(instrumented, stdin, None, prefix, runtime)
    lines = actual.splitlines(keepends=True)
    if not lines or "".join(lines[:-1]) != expected:
        raise RuntimeError(f"stack instrumentation changed output: {prefix}")
    peak = int(lines[-1])
    if not 0 <= peak <= (1 << 20) - 16:
        raise RuntimeError(f"stack peak exceeds the 1 MiB budget: {peak}")
    return peak


def preserved_registers(assembly, callee):
    """A scalar ILP32 caller with 13 args, independent s sentinels and sp checks."""
    lines = [".globl main", "main:", "  addi sp, sp, -80", "  sw ra, 76(sp)",
             "  sw sp, 20(sp)"]
    for i in range(12):
        lines.extend([f"  sw s{i}, {24 + i * 4}(sp)", f"  li s{i}, {100 + i}"])
    for i in range(8):
        lines.append(f"  li a{i}, {i + 1}")
    for i in range(8, 13):
        lines.extend([f"  li t0, {i + 1}", f"  sw t0, {(i - 8) * 4}(sp)"])
    lines.extend([f"  call {callee}", "  sw a0, 72(sp)", "  lw t0, 20(sp)",
                  "  bne sp, t0, .Lc10_abi_fail", "  andi t0, sp, 15",
                  "  bnez t0, .Lc10_abi_fail"])
    for i in range(12):
        lines.extend([f"  li t0, {100 + i}", f"  bne s{i}, t0, .Lc10_abi_fail"])
    lines.extend(["  lw a0, 72(sp)", "  call println_i32", "  li a0, 1",
                  "  call println_i32", "  j .Lc10_abi_done", ".Lc10_abi_fail:",
                  "  li a0, -1", "  call println_i32", ".Lc10_abi_done:"])
    for i in range(12):
        lines.append(f"  lw s{i}, {24 + i * 4}(sp)")
    lines.extend(["  lw ra, 76(sp)", "  addi sp, sp, 80", "  li a0, 0", "  ret"])
    return rename_main(assembly) + "\n" + "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path)
    parser.add_argument("--assembly-run", action="append", default=[], metavar="RUN_DIR",
                        help="only check existing */program.s files; repeat for both modes")
    args = parser.parse_args()
    output = args.output_dir or Path(tempfile.mkdtemp(prefix="boundaries-", dir=ROOT / "target/tests"))
    output.mkdir(parents=True, exist_ok=True)
    output = output.resolve()
    if args.assembly_run:
        jobs = [(i, source) for i, run in enumerate(args.assembly_run)
                for source in sorted(Path(run).resolve().glob("*/program.s"))]
        if not jobs:
            parser.error("no */program.s files found in --assembly-run directories")

        def check(job):
            index, source = job
            directory = output / str(index) / source.parent.name
            directory.mkdir(parents=True, exist_ok=True)
            obj = directory / "program.o"
            command(["clang-22", *TARGET, "-c", "-x", "assembler", source, "-o", obj],
                    directory / "assembler")
            return {"assembly": str(source), **relocation_ranges(obj)}

        with ThreadPoolExecutor(max_workers=4) as pool:
            checks = list(pool.map(check, jobs))
        (output / "assembly-summary.json").write_text(json.dumps(checks, indent=2) + "\n")
        print(f"{len(checks)} assemblies and local control-flow relocation ranges passed")
        print(f"artifacts: {output}")
        return
    far = output / "far-loop.rx"
    far.write_text("use rx::core::*;\nfn main() {\n let n=get_i32();\n"
                   " if n < 0 { return; }\n let mut go=n>0;\n while go {\n"
                   + "  print_i32(0);\n" * 70000
                   + "  go=false;\n }\n println_i32(7);\n}\n")
    recursive = output / "recursive.rx"
    recursive.write_text("""use rx::core::*;
fn dive(n: i32) -> i32 {
    let mut a: [i32; 128] = [0; 128];
    a[0] = n;
    if n == 0 { a[0] } else { let next = dive(n - 1); next + a[0] }
}
fn main() { println_i32(dive(get_i32())); }
""")
    probe = output / "probe.rx"
    parameters = ", ".join(f"a{i}: i32" for i in range(13))
    probe.write_text("use rx::core::*;\nfn probe(" + parameters + ") -> i32 { "
                     + " + ".join(f"a{i}" for i in range(13))
                     + " }\nfn main() {}\n")
    runtime = output / "tracked-runtime.s"
    runtime.write_text(track_stack(RUNTIME.read_text(), "runtime"))
    live_dir = ROOT / "tests/official/codegen/live-state-calls"
    live = json.loads((live_dir / "manifest.json").read_text())[0]
    deep = next(io for io in live["io"] if io["input"].endswith("deep.in"))
    large_dir = ROOT / "tests/official/codegen/comprehensive-large-frame"
    large = json.loads((large_dir / "manifest.json").read_text())[0]
    large_io = large["io"][0]
    results = {}
    for mode in ("stack", "linear"):
        asm = output / f"far-{mode}.s"
        obj = compile_rx(far, mode, asm)
        ranges = relocation_ranges(obj)
        if ranges["largest_local_distance"] <= 1 << 20:
            raise RuntimeError("far-control fixture did not exceed the JAL limit")
        for i, (stdin, expected) in enumerate([
            ("-1\n", ""), ("0\n", "7\n"), ("1\n", "0" * 70000 + "7\n")
        ]):
            run_program(asm, stdin, expected, output / f"far-{mode}-{i}")
        abi = output / f"abi-{mode}.s"
        compile_rx(probe, mode, abi)
        symbol = re.search(r"^\.globl (\S*probe)\s*$", abi.read_text(), re.M).group(1)
        abi.write_text(preserved_registers(abi.read_text(), symbol))
        relocation_ranges(assemble(abi))
        run_program(abi, "", "91\n1\n", output / f"abi-{mode}")
        peaks = {}
        for name, source, stdin, expected in [
            ("recursive-64", recursive, "64\n", "2080\n"),
            ("official-recursive-deep", live_dir / live["source"],
             (live_dir / deep["input"]).read_text(), (live_dir / deep["output"]).read_text()),
            ("official-large-frame", large_dir / large["source"],
             (large_dir / large_io["input"]).read_text(), (large_dir / large_io["output"]).read_text())
        ]:
            original = output / f"{name}-{mode}.s"
            compile_rx(source, mode, original)
            peaks[name] = stack_peak(original, runtime, stdin, expected,
                                     output / f"tracked-{name}-{mode}")
        results[mode] = {"far_control": ranges, "far_executions": 3,
                         "external_abi": "13 scalar args; all s0-s11; sp restored/aligned; a0 result",
                         "stack_peaks_bytes": peaks}
        print(f"{mode}: far control, external ABI and stack peaks passed: {peaks}", flush=True)
    (output / "summary.json").write_text(json.dumps({
        "note": "Stack peaks include generated/runtime frames and exclude the 16-byte observer frame; instrumented profiles are not performance baselines.",
        "results": results
    }, indent=2) + "\n")
    print(f"artifacts: {output}")


if __name__ == "__main__":
    main()
