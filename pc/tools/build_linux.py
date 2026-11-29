"""Builds a native Linux x86-64 binary of RunnerRecompiled from your GOG copy."""
import argparse
import concurrent.futures as cf
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from rebase_pe import rebase  # noqa: E402
from selfbuild import GAME_EXE, CRT, PHYSX, GAME_DLLS, CATALOGS, sha256, fail, find_by_hash  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description="Build native Linux x86-64 binary.")
    ap.add_argument("--game", required=True, help="GOG install folder")
    ap.add_argument("--crt", required=True, help="folder with msvcr80.dll and msvcp80.dll")
    ap.add_argument("--physx", required=True, help="folder with PhysXCore.dll and PhysXCooking.dll")
    ap.add_argument("--llvm", default="/usr/lib64", help="folder with libLLVM*.so")
    ap.add_argument("--workspace", default="linuxbuild", help="output folder")
    args = ap.parse_args()

    binaries = os.path.join(args.game, "Binaries")
    exe = os.path.join(binaries, "MirrorsEdge.exe")
    print("[1/4] Checking game and runtime DLLs")
    if not os.path.isfile(exe) or sha256(exe) != GAME_EXE:
        fail("MirrorsEdge.exe is missing or not the supported GOG build.")

    sources = {}
    for col in range(2):
        pair = {n: find_by_hash(n, w[col], [os.path.abspath(args.crt)]) for n, w in CRT.items()}
        if all(pair.values()):
            sources.update(pair)
            break
    if len(sources) != 2:
        fail("msvcr80.dll / msvcp80.dll matching expected SHA-256 not found in --crt.")

    for name, want, *_ in PHYSX:
        p = find_by_hash(name, want, [os.path.abspath(args.physx)])
        if not p:
            fail(f"{name} matching expected SHA-256 not found in --physx.")
        sources[name] = p

    work = os.path.abspath(args.workspace)
    pc_bin = os.path.join(work, "work", "pc", "Binaries")
    deps = os.path.join(work, "work", "pc-deps")
    rebased = os.path.join(deps, "rebased")
    recomp = os.path.join("work", "pc-recomp")
    for folder in (pc_bin, rebased, os.path.join(work, recomp)):
        os.makedirs(folder, exist_ok=True)

    print("[2/4] Preparing and rebasing DLLs")
    shutil.copyfile(exe, os.path.join(pc_bin, "MirrorsEdge.exe"))
    for name in CRT:
        shutil.copyfile(sources[name], os.path.join(deps, name))
    for name, _, base, want in PHYSX:
        out = os.path.join(rebased, name)
        rebase(sources[name], out, base)
        if sha256(out) != want:
            fail(f"{name} SHA-256 mismatch after rebasing.")
    for name, base, want in GAME_DLLS:
        src = os.path.join(binaries, name)
        if not os.path.isfile(src):
            fail(f"{name} missing from {binaries}")
        out = os.path.join(rebased, name)
        rebase(src, out, base)
        if sha256(out) != want:
            fail(f"{name} SHA-256 mismatch after rebasing.")

    print("[3/4] Cataloging functions (parallel)")
    def catalog(binary, out):
        stamp_file = os.path.join(work, out, ".catalog")
        if os.path.isfile(os.path.join(work, out, "catalog.json")) and os.path.isfile(stamp_file):
            return
        subprocess.run([sys.executable, "-I", os.path.join(HERE, "catalog.py"), binary,
                        "--llvm", args.llvm, "--out", out], cwd=work, check=True, stdout=subprocess.DEVNULL)
        open(stamp_file, "w").write("ok")

    with cf.ThreadPoolExecutor(len(CATALOGS) + 1) as ex:
        list(ex.map(lambda item: catalog(*item), [("work/pc/Binaries/MirrorsEdge.exe", recomp)] +
                    [(binary, os.path.join(recomp, tag)) for tag, binary in CATALOGS]))

    print("[4/4] Lifting C code and compiling native Linux binary")
    subprocess.run([sys.executable, "-I", os.path.join(HERE, "build_pc_runtime.py"),
                    "--toolchain", args.llvm, "--work", recomp, "--linux"], cwd=work, check=True)
    print(f"\nDone! Binary is at: {os.path.join(work, recomp, 'bin-linux', 'me_pc')}")


if __name__ == "__main__":
    main()
