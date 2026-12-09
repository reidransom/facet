"""Generate a per-profile Ninja graph and run the requested mise task."""

import os
import platform
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

WARN = "-Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wstrict-prototypes -Wformat=2 -Wundef"
HARDEN = "-O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2 -fstack-protector-strong"
SAN = "-O1 -g -fno-omit-frame-pointer -fsanitize="
# Object flags, link flags (all builds also link pthreads).
PROFILES = {
    "release": (HARDEN + " -fPIE", "-pie -Wl,-z,relro,-z,now"),
    "static": (HARDEN, "-static"),
    "debug": ("-O0 -g3", ""),
    "test": ("-O1 -g", ""),
    "asan": (SAN + "address,undefined", "-fsanitize=address,undefined"),
    "tsan": (SAN + "thread", "-fsanitize=thread"),
    "fuzz": (SAN + "fuzzer-no-link,address,undefined", "-fsanitize=fuzzer,address,undefined"),
}
VENDOR = (
    "yyjson/yyjson.c tomlc17/tomlc17.c cwalk/cwalk.c stb_ds/stb_ds_impl.c "
    "optparse/optparse_impl.c libyaml/api.c libyaml/dumper.c libyaml/emitter.c "
    "libyaml/loader.c libyaml/parser.c libyaml/reader.c libyaml/scanner.c libyaml/writer.c"
).split()


def ninja_path(path):
    return str(path).replace("$", "$$").replace(" ", "$ ").replace(":", "$:")


def flags(args):
    return shlex.join(args).replace("$", "$$")


def compiler(profile):
    if profile != "static":
        return shlex.split(os.environ.get("CC", "clang"))
    if "STATIC_CC" in os.environ:
        return shlex.split(os.environ["STATIC_CC"])
    if shutil.which("musl-gcc"):
        return ["musl-gcc"]
    return ["zig", "cc", "-target", f"{platform.machine()}-linux-musl"]


def build(profile, directory, name):
    root = directory / profile
    root.mkdir(parents=True, exist_ok=True)
    cflags, ldflags = PROFILES[profile]
    common = ["-D_POSIX_C_SOURCE=200809L", "-DYAML_DECLARE_STATIC", "-Iinclude", "-Isrc"]
    for subdir in ("", "yyjson", "tomlc17", "libyaml", "stb_ds", "cwalk", "optparse", "utest"):
        common.extend(["-isystem", str(Path("third_party") / subdir)])
    if version := os.environ.get("VERSION"):
        common.append(f'-DFACET_VERSION_STRING="{version}"')
    graph = [
        f"builddir = {ninja_path(root)}",
        f"cc = {flags(compiler(profile))}",
        f"cflags = {flags(common)} -std=c17 {cflags}",
        f"libs = {ldflags} -lpthread",
        "rule compile",
        "  command = $cc $cflags $warnings -MD -MF $out.d -c $in -o $out",
        "  depfile = $out.d",
        "  deps = gcc",
        "rule link",
        "  command = $cc $in $libs -o $out",
    ]

    def edge(out, rule, inputs):
        graph.append(f"build {ninja_path(out)}: {rule} " + " ".join(map(ninja_path, inputs)))
        return out

    def obj(source, dest, warnings=WARN):
        out = edge(root / dest.with_suffix(".o"), "compile", [source])
        graph.append(f"  warnings = {warnings}")
        return out

    main = Path("src/main.c")
    objects = [obj(src, src) for src in sorted(main.parent.glob("*.c")) if src != main]
    objects.extend(obj(Path("third_party") / src, Path("vendor") / src, "-w -DHAVE_CONFIG_H") for src in VENDOR)
    targets = []
    binary = root / name
    if profile != "fuzz":
        targets.append(edge(binary, "link", [obj(main, main), *objects]))
    tests = []
    if profile in ("test", "asan", "tsan", "fuzz"):
        fuzz = profile == "fuzz"
        pattern = "fuzz/fuzz_*.c" if fuzz else "unit/test_*.c"
        for src in sorted(Path("tests").glob(pattern)):
            test_obj = obj(src, src)
            dest = root / ("" if fuzz else "unit") / src.stem
            tests.append(edge(dest, "link", [test_obj, *objects]))
        targets.extend(tests)
    if not targets:
        print("No fuzz targets found in tests/fuzz/fuzz_*.c")
        return
    graph.append("default " + " ".join(map(ninja_path, targets)))
    manifest = root / "build.ninja"
    manifest.write_text("\n".join(graph) + "\n")
    subprocess.run(["ninja", "-f", manifest], check=True)
    if profile in ("release", "debug", "static"):
        shutil.copy2(binary, name)
    elif profile == "fuzz":
        print("Built fuzz targets:", *tests)
    else:
        for test in tests:
            print(f"=== Running {test} ===", flush=True)
            subprocess.run([test.resolve()], check=True)
        env = {**os.environ, "FACET_BIN": str(binary.resolve())}
        for script in sorted(Path("tests/integration").glob("test_*.sh")):
            print(f"=== Running {script} ===", flush=True)
            subprocess.run(["bash", script], env=env, check=True)


if __name__ == "__main__":
    profile = sys.argv[1]
    directory = Path(os.environ.get("BUILD_DIR", "build"))
    name = os.environ.get("TARGET", "facet")
    if profile == "clean":
        if directory.resolve() in (Path.cwd(), *Path.cwd().parents):
            sys.exit("Refusing to remove the project directory or its parent")
        if directory.exists():
            shutil.rmtree(directory)
        Path(name).unlink(missing_ok=True)
    else:
        build(profile, directory, name)
