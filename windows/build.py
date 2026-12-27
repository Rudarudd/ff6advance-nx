"""Build the public desktop host or a private Win64 player. Only local codegen sees the ROM."""
from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import tomllib
import urllib.request
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
FORK = "https://github.com/Rudarudd/ff6advance-nx.git"
TARGET = "FinalFantasyViSNESRecomp"
GIT_URL = "https://github.com/git-for-windows/git/releases/download/v2.56.1.windows.2/MinGit-2.56.1.2-64-bit.zip"
GIT_SHA = "e9a9cad9be796c049d2bf709aadb728d85615011675b8e0c67548bda66f30d28"
LOG = ROOT / "windows-build.log"


def note(line):
    print(line, flush=True)
    with LOG.open("a", encoding="utf-8") as f:
        print(line, file=f)


def run(*args, cwd, quiet=False):
    args = [str(x) for x in args]
    if quiet:
        return subprocess.check_output(args, cwd=cwd, text=True).strip()
    with subprocess.Popen(args, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, errors="replace", encoding="utf-8") as p:
        with LOG.open("a", encoding="utf-8") as f:
            for line in p.stdout:
                print(line, end="", flush=True)
                f.write(line)
        if p.wait():
            raise RuntimeError(f"{Path(args[0]).name} failed with exit code {p.returncode}")


def download(url, dest, expected):
    dest.parent.mkdir(parents=True, exist_ok=True)
    temp = dest.with_suffix(".partial")
    try:
        with urllib.request.urlopen(url, timeout=120) as response, temp.open("wb") as out:
            shutil.copyfileobj(response, out)
        with temp.open("rb") as f:
            if hashlib.file_digest(f, "sha256").hexdigest() != expected.lower():
                raise ValueError("Download failed SHA-256 verification: " + dest.name)
        temp.replace(dest)
    finally:
        temp.unlink(missing_ok=True)


def prepare_tools(pack):
    env = os.environ
    env["PYTHONUTF8"] = "1"
    env["RETCOMM_TOOLCHAIN_DIR"] = str(pack)
    env["CMAKE_GENERATOR"] = "Ninja"
    env["SDL3_DIR"] = str(pack / "deps/lib/cmake/SDL3")
    env["ZLIB_ROOT"] = str(pack / "deps")
    for var, exe in (("CC", "clang"), ("CXX", "clang++"), ("AR", "llvm-ar"), ("RANLIB", "llvm-ranlib")):
        env[var] = str(pack / f"bin/{exe}.exe")
    env["PATH"] = os.pathsep.join([str(pack / "python"), str(pack / "bin"), env["PATH"]])
    if not shutil.which("git"):
        folder = pack.parent / "mingit-2.56.1.2"
        if not (folder / "cmd/git.exe").is_file():
            note("Downloading portable Git for Windows.")
            archive = folder.parent / (folder.name + ".zip")
            download(GIT_URL, archive, GIT_SHA)
            with zipfile.ZipFile(archive) as z:
                z.extractall(folder)
            archive.unlink()
        env["PATH"] = str(folder / "cmd") + os.pathsep + env["PATH"]


def git(repo, *args, quiet=False):
    return run("git", "-c", "core.autocrlf=false", "-c", "core.longpaths=true",
               *args, cwd=repo, quiet=quiet)


def checkout_folder():
    local = ROOT / "windows-local"
    # Always honor an existing installation, including its saves.
    if local.exists() or not os.environ.get("LOCALAPPDATA"):
        return local
    synced = any(p.casefold() == "onedrive" or p.casefold().startswith("onedrive - ")
                 for p in ROOT.parts)
    for key in ("OneDrive", "OneDriveConsumer", "OneDriveCommercial"):
        if os.environ.get(key) and ROOT.is_relative_to(Path(os.environ[key])):
            synced = True
    if synced:
        return Path(os.environ["LOCALAPPDATA"]) / "FF6AdvanceBuild" / "windows-local"
    return local


def checkout():
    # Never reset a real working tree or move a directory just opened by Git.
    if (ROOT / ".git").exists() and (ROOT / "CMakeLists.txt").is_file():
        return ROOT
    root = checkout_folder()
    note("Windows build folder: " + str(root))
    marker = root / ".ff6-setup-pending"
    if not root.exists():
        root.mkdir(parents=True)
        marker.write_text(FORK, encoding="utf-8")
    elif not marker.is_file():
        if (root / ".git").exists() and (root / "windows/build.py").is_file():
            return root
        raise RuntimeError(f"Folder already in use: {root}. Extract into a fresh local folder.")
    elif marker.read_text(encoding="utf-8") != FORK:
        raise RuntimeError(f"Another installation is using {root}.")

    # A failed fetch can resume in place. Never delete or force-checkout files.
    if not (root / ".git/HEAD").exists():
        git(root, "init", "-q", "-b", "main")
    if "origin" not in git(root, "remote", quiet=True).splitlines():
        git(root, "remote", "add", "origin", FORK)
    elif git(root, "remote", "get-url", "origin", quiet=True) != FORK:
        raise RuntimeError(f"Unexpected Git origin in {root}. Use a fresh local folder.")
    if not git(root, "branch", "--list", "windows", quiet=True):
        git(root, "fetch", "--depth=1", "--no-tags", "origin", "refs/heads/windows")
        git(root, "checkout", "-b", "windows", "FETCH_HEAD")
    if (root / "windows/build.py").read_bytes() != Path(__file__).read_bytes():
        raise RuntimeError("Windows setup changed. Extract a fresh Windows ZIP into a new local folder.")
    marker.unlink()
    return root


def dependencies(root):
    git(root, "submodule", "update", "--init", "--recursive", "--jobs", "4")
    for name in ("snesrecomp", "recomp-ui"):
        patch = root / "switch/patches" / (name + "-switch.patch")
        sub = root / name
        if subprocess.run(["git", "apply", "--reverse", "--check", str(patch)], cwd=sub,
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
            git(sub, "apply", "--check", str(patch))
            git(sub, "apply", str(patch))


def ensure_rust(root, cache):
    # Use the framework's pinned compiler. Keep rustup and Cargo state private.
    ver = tomllib.loads((root / "snesrecomp/recompiler-rs/rust-toolchain.toml").read_text())["toolchain"]["channel"]
    # Match the portable LLVM-MinGW pack. The GNU target needs libgcc.
    channel = ver + "-x86_64-pc-windows-gnullvm"
    rustup = cache / "rustup.exe"
    os.environ["RUSTUP_HOME"] = str(cache / "rustup")
    os.environ["CARGO_HOME"] = str(cache / "cargo")
    os.environ["RUSTUP_TOOLCHAIN"] = channel
    os.environ.pop("CARGO_TARGET_DIR", None)
    os.environ.pop("SNESRECOMP_NATIVE_ANALYZER", None)
    binary_dir = cache / "rustup/toolchains" / channel / "bin"
    if not (binary_dir / "cargo.exe").is_file():
        note(f"Preparing private Rust {ver} for the native analyzer.")
        url = "https://static.rust-lang.org/rustup/dist/x86_64-pc-windows-gnu/rustup-init.exe"
        if not rustup.exists():
            with urllib.request.urlopen(url + ".sha256", timeout=60) as response:
                expected = response.read().decode("ascii").split()[0]
            download(url, rustup, expected)
        run(rustup, "toolchain", "install", channel, "--profile", "minimal", "--no-self-update", cwd=root)
    os.environ["PATH"] = str(binary_dir) + os.pathsep + os.environ["PATH"]
    os.environ["CARGO_TARGET_X86_64_PC_WINDOWS_GNULLVM_LINKER"] = os.environ["CC"]
    run(binary_dir / "cargo.exe", "--version", cwd=root)


def identity(path):
    items = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        key, sep, value = line.split("#")[0].partition("=")
        if sep:
            items[key.strip()] = value.strip().strip('"')
    return items


def read_rom(path, info):
    size = int(info["rom_size"])
    if path.stat().st_size not in (size, size + 512):
        raise ValueError("Expected a 4 MiB SNES Advance v1.8 Regular file with optional 512-byte copier header.")
    content = path.read_bytes()
    if len(content) == size + 512:
        content = content[512:]
    if hashlib.sha256(content).hexdigest() != info["expected_sha256"]:
        raise ValueError("ROM mismatch. Select SNES Advance v1.8 Regular with no additional patches. "
                         "Expected CRC32 " + info["expected_crc32"].upper() + ".")
    return content


def choose_rom():
    dialog = """[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
Add-Type -AssemblyName System.Windows.Forms
$d = New-Object System.Windows.Forms.OpenFileDialog
$d.Title = 'Choose your FFVI SNES Advance v1.8 Regular file'
$d.Filter = 'SNES image (*.sfc, *.smc)|*.sfc;*.smc'
if ($d.ShowDialog() -eq 'OK') { [Console]::WriteLine($d.FileName) }"""
    result = subprocess.check_output(["powershell.exe", "-NoProfile", "-STA", "-Command", dialog],
                                     encoding="utf-8").strip()
    if not result:
        raise ValueError("File selection cancelled.")
    return Path(result)


def generate(root, data):
    # Run the fork's dialogue loader on private copies. The game reads the
    # original image at runtime. Never rewrite the checked-in layout.
    with tempfile.TemporaryDirectory(dir=root, prefix="build-private-") as td:
        work = Path(td)
        raw, modified = work / "input.sfc", work / "generation.sfc"
        cfg = work / "recomp"
        shutil.copytree(root / "recomp", cfg, ignore=shutil.ignore_patterns("funcs.h"))
        raw.write_bytes(data)
        run(sys.executable, root / "tools/lang/loader.py", raw, modified,
            root / "recomp/disassembly-layout.json", cfg / "disassembly-layout.json", cwd=root)
        run(sys.executable, root / "snesrecomp/snesrecomp_cli.py", "generate",
            "--rom", modified, "--cfg-dir", cfg, "--out-dir", root / "src/gen",
            "--funcs-h", root / "recomp/funcs.h", "--project-root", root,
            "--source-root", root / "src", "--expected-sha256",
            hashlib.sha256(modified.read_bytes()).hexdigest(), cwd=root)
    if not (root / "src/gen/dispatch_v2.c").is_file():
        raise RuntimeError("The generator did not produce its dispatch table.")


def build(root, host):
    out = root / ("build-windows-host" if host else "build-windows")
    run("cmake", "-S", root, "-B", out, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-DSNESRECOMP_SETUP_HOST=" + ("ON" if host else "OFF"), "-DSNESRECOMP_ENABLE_TRACE=OFF",
        "-DSNESRECOMP_SDL_BACKEND=SDL3", "-DSNESRECOMP_SDL3_FETCH=OFF", cwd=root)
    run("cmake", "--build", out, "--target", TARGET, "--parallel",
        str(min(8, os.cpu_count() or 2)), cwd=root)
    exe = out / (TARGET + ".exe")
    if not exe.is_file():
        raise RuntimeError("CMake finished without the expected Windows executable.")
    return exe


def defaults(out):
    (out / "saves").mkdir(exist_ok=True)
    config = out / "config.ini"
    if not config.exists():
        config.write_text("[Graphics]\nRenderer = opengl\nOutputMethod = OpenGL\n"
                          "WindowScale = 3\nFullscreen = 0\n", encoding="ascii")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("rom", nargs="?", type=Path)
    parser.add_argument("--host-only", action="store_true", help="Build just the ROM-free desktop host.")
    parser.add_argument("--check", action="store_true", help="Verify the local image and stop.")
    parser.add_argument("--no-launch", action="store_true")
    parser.add_argument("--rebuild", action="store_true")
    parser.add_argument("--checkout-only", action="store_true", help="Prepare local sources, then stop.")
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("The player requires 64-bit Windows.")
    LOG.write_text("", encoding="utf-8")
    pack = Path(os.environ["FF6_PACK"])
    prepare_tools(pack)
    root = checkout()
    if args.checkout_only:
        note("Local branch ready in " + str(root))
        return
    out = root / "build-windows"
    exe = out / (TARGET + ".exe")
    cached = out / "selected-rom.txt"
    if args.host_only:
        dependencies(root)
        note("Building the Windows host without any game files.")
        note("Host compiled: " + str(build(root, True)))
        return
    rom = args.rom
    if not rom and not args.check and cached.is_file():
        candidate = Path(cached.read_text(encoding="utf-8"))
        if candidate.is_file():
            rom = candidate
    rom = (rom or choose_rom()).resolve()
    data = read_rom(rom, identity(root / "rom_identity.txt"))
    note("Verified SNES Advance v1.8 Regular.")
    if args.check:
        return
    marker = out / "build-ok"
    if args.rebuild or not (exe.is_file() and marker.is_file()):
        marker.unlink(missing_ok=True)
        note("Preparing the pinned framework and launcher.")
        dependencies(root)
        ensure_rust(root, pack.parent)
        note("Generating the private player from your verified file.")
        generate(root, data)
        note("Compiling the Windows x64 player. The first build can take several minutes.")
        exe = build(root, False)
        marker.write_text("ok", encoding="ascii")
    defaults(out)
    cached.write_text(str(rom), encoding="utf-8")
    note("Player ready: " + str(exe))
    if not args.no_launch:
        note("Starting the player.")
        run(exe, "--no-launcher", rom, cwd=out)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError, zipfile.BadZipFile) as e:
        note("Stopped: " + str(e))
        raise SystemExit(1)
