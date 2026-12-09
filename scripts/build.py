"""Generate a per-profile Ninja graph and run the requested mise task."""

import os
import platform
import re
import shlex
import shutil
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path

WARN = "-Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wstrict-prototypes -Wformat=2 -Wundef"
HARDEN = "-O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2 -fstack-protector-strong"
SAN = "-O1 -g -fno-omit-frame-pointer -fsanitize="
# Object and link flags shared across hosts.
PROFILES = {
    "release": (HARDEN, ""),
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

# Zig CPU models, not host defaults. ARMv5 uses the soft-float ABI; v6/v7
# use hard-float VFP, without requiring NEON or ARMv7-only instructions on v6.
ARCHES = {
    "x86_64_v1": ("x86_64", "x86_64"),
    "x86_64_v2": ("x86_64", "x86_64_v2"),
    "x86_64_v3": ("x86_64", "x86_64_v3"),
    "arm64": ("aarch64", "baseline"),
    "armv5": ("arm", "arm926ej_s"),
    "armv6": ("arm", "arm1136jf_s"),
    "armv7": ("arm", "generic+v7a+vfp3d16-neon-d32"),
    "riscv64": ("riscv64", "baseline"),
}


def release_tag():
    tag = os.environ.get("RELEASE_TAG")
    if tag is None:
        version = os.environ.get("VERSION")
        if version is None:
            header = Path("include/facet.h").read_text()
            version = re.search(r'^#define FACET_VERSION_STRING "([^"]+)"$', header, re.M)[1]
        tag = "v" + version
    if not re.fullmatch(r"v[0-9][0-9a-zA-Z_.-]{0,126}", tag):
        sys.exit("RELEASE_TAG must be a v-prefixed release version")
    return tag


def cross_build(directory, package):
    os_name = os.environ.get("FACET_PLATFORM")
    arch = os.environ.get("FACET_ARCH")
    if os_name not in ("linux", "macos", "windows") or arch not in ARCHES:
        sys.exit(f"Set FACET_PLATFORM to linux, macos, or windows and FACET_ARCH to one of: {', '.join(ARCHES)}")
    machine, cpu = ARCHES[arch]
    if os_name != "linux" and machine not in ("x86_64", "aarch64"):
        sys.exit(f"{arch} is not supported on {os_name}")
    cflags = HARDEN
    if os_name == "linux":
        abi = {"armv5": "musleabi", "armv6": "musleabihf", "armv7": "musleabihf"}.get(arch, "musl")
        cflags += " -ffunction-sections -fdata-sections"
        triple, libs = f"{machine}-linux-{abi}", "-static -Wl,--gc-sections -lpthread"
    elif os_name == "windows":
        triple, libs = f"{machine}-windows-gnu", "-lntdll"
    else:
        triple, libs = f"{machine}-macos", "-lpthread"
    tag = release_tag()
    name = "facet.exe" if os_name == "windows" else "facet"
    root = directory / "cross" / f"{os_name}-{arch}"
    cc = ["zig", "cc", "-target", triple, f"-mcpu={cpu}"]
    build("cross", root, name, cc, cflags, libs + " -s", os_name, tag[1:])
    binary = root / name
    if not package:
        print(binary)
        return
    dist = Path("dist")
    dist.mkdir(exist_ok=True)
    base = dist / f"facet-{tag}-{os_name}-{arch}"
    if os_name == "windows":
        archive = Path(f"{base}.zip")
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as out:
            out.write(binary, name)
    else:
        archive = Path(f"{base}.tar.gz")
        with tarfile.open(archive, "w:gz") as out:
            out.add(binary, arcname=name)
        if (os_name, arch) == ("linux", "x86_64_v1"):
            shutil.copyfile(archive, dist / f"facet-{tag}-linux-amd64.tar.gz")
    print(archive)


def ninja_path(path):
    return str(path).replace("$", "$$").replace(" ", "$ ").replace(":", "$:")


def flags(args):
    command = subprocess.list2cmdline(args) if os.name == "nt" else shlex.join(args)
    return command.replace("$", "$$")


def compiler(profile):
    machine = platform.machine().lower()
    machine = {"arm64": "aarch64", "amd64": "x86_64"}.get(machine, machine)
    if profile != "static":
        if os.name == "nt" and "CC" not in os.environ:
            return ["zig", "cc", "-target", f"{machine}-windows-gnu"]
        return shlex.split(os.environ.get("CC", "clang"))
    if "STATIC_CC" in os.environ:
        return shlex.split(os.environ["STATIC_CC"])
    if shutil.which("musl-gcc"):
        return ["musl-gcc"]
    return ["zig", "cc", "-target", f"{machine}-linux-musl"]


def build(profile, root, name, cc, cflags, libs, os_name, version):
    root.mkdir(parents=True, exist_ok=True)
    common = ["-DYAML_DECLARE_STATIC", "-Iinclude", "-Isrc"]
    if os_name == "windows":
        common += ["-D_WIN32_WINNT=0x0a00", "-DNTDDI_VERSION=0x0A000006", "-D_FILE_OFFSET_BITS=64"]
    elif os_name in ("macos", "darwin"):
        common.append("-D_DARWIN_C_SOURCE")
    else:
        common.append("-D_POSIX_C_SOURCE=200809L")
    for subdir in ("", "yyjson", "tomlc17", "libyaml", "stb_ds", "cwalk", "optparse", "utest"):
        common.extend(["-isystem", str(Path("third_party") / subdir)])
    if version:
        common.append(f'-DFACET_VERSION_STRING="{version}"')
    graph = [
        f"builddir = {ninja_path(root)}",
        f"cc = {flags(cc)}",
        f"cflags = {flags(common)} -std=c17 {cflags}",
        f"libs = {libs}",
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
        if os_name == "windows":
            graph.append("  libs = $libs -municode")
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
    if profile == "cross":
        return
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
    name = os.environ.get("TARGET", "facet.exe" if os.name == "nt" else "facet")
    if profile == "clean":
        if directory.resolve() in (Path.cwd(), *Path.cwd().parents):
            sys.exit("Refusing to remove the project directory or its parent")
        if directory.exists():
            shutil.rmtree(directory)
        Path(name).unlink(missing_ok=True)
    elif profile in ("cross", "package"):
        cross_build(directory, profile == "package")
    else:
        cflags, ldflags = PROFILES[profile]
        os_name = "linux" if profile == "static" else platform.system().lower()
        if profile == "release" and os_name == "linux":
            cflags += " -fPIE"
            ldflags += " -pie -Wl,-z,relro,-z,now"
        ldflags += " -lntdll" if os_name == "windows" else " -lpthread"
        build(profile, directory / profile, name, compiler(profile), cflags,
              ldflags, os_name, os.environ.get("VERSION"))
