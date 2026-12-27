"""Builds the recompiled code, the test harness and the boot harness.

Usage:
    python tools/recomp/build.py                 # build both targets
    python tools/recomp/build.py --run test      # ...and run the tests
    python tools/recomp/build.py --run boot      # ...and boot main.dol
    python tools/recomp/build.py --release       # optimize across files (MSVC
                                                 # /GL /LTCG): a few % faster,
                                                 # each build ~70 s
    python tools/recomp/build.py --release --dist  # ...and put the game program
                                                 # in build/recomp/dist
    python tools/recomp/build.py --release --pgo --dist  # ...optimized with a
                                                 # profile of a run through
                                                 # the park (MSVC): ~8% less
                                                 # time per frame
    python tools/recomp/build.py --public        # a release build without the
                                                 # debug settings menu, put
                                                 # together in Releases/ for
                                                 # publishing (boot.exe is
                                                 # the public one until the
                                                 # next build)
    python tools/recomp/build.py --android       # the Android app (arm64), as
                                                 # build/recomp/android/PokePark.apk
    python tools/recomp/build.py --android --install  # ...and install it with adb

Uses MSVC on Windows (found through vswhere) and cc elsewhere. For Android,
the NDK (ANDROID_NDK_HOME, else the newest in the Android SDK) and the SDK's
build tools and platform (ANDROID_HOME, else %LOCALAPPDATA%\\Android\\Sdk).
"""

import argparse
import glob
import shutil
import os
import subprocess
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OUT = os.path.join(ROOT, "build", "recomp")
GEN = os.path.join(OUT, "gen")
OBJ = os.path.join(OUT, "obj")
DOL = os.path.join(ROOT, "orig", "R8AE01", "sys", "main.dol")
if not os.path.exists(DOL):  # only the disc extracted (dtk disc extract)
    DOL = os.path.join(ROOT, "orig", "R8AE01", "disc", "sys", "main.dol")

TARGETS = {
    "test": [
        os.path.join(ROOT, "recomp", "tests", "test_recomp.cpp"),
        # Decompiled game code, built natively as the reference.
        os.path.join(ROOT, "src", "flib", "CodepointConvert.cpp"),
        os.path.join(ROOT, "src", "flib", "FName.cpp"),
        os.path.join(ROOT, "recomp", "boot", "disc_verify.c"),
        os.path.join(ROOT, "recomp", "boot", "wii_save.c"),
    ],
    "boot": sorted(s for s in glob.glob(os.path.join(ROOT, "recomp", "boot", "*.c")) +
                   glob.glob(os.path.join(ROOT, "recomp", "gpu", "*.c")) if not s.endswith("_android.c")),
}
LIBS = {"boot": ["opengl32.lib", "user32.lib", "gdi32.lib", "ole32.lib", "windowscodecs.lib", "shell32.lib", "uuid.lib"]}
DEFINES = ["RECOMP_TRACE", "RECOMP_DEBUG_MENU"]
VULKAN = None  # the Vulkan SDK's folder, if there is one (vulkan_sdk)


def vcvars():
    vswhere = os.path.join(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"),
                           "Microsoft Visual Studio", "Installer", "vswhere.exe")
    path = subprocess.check_output([vswhere, "-latest", "-products", "*", "-property", "installationPath"],
                                   text=True).strip()
    return os.path.join(path, "VC", "Auxiliary", "Build", "vcvars64.bat")


def stale(src, obj):
    return not os.path.exists(obj) or os.path.getmtime(obj) < os.path.getmtime(src)


# The Vulkan SDK (VULKAN_SDK, else the newest in C:\VulkanSDK): its headers
# and glslc, for the Vulkan device (vk_backend.c). The game loads Vulkan
# itself and needs none of it to run. Without it the device is left out.
def vulkan_sdk():
    sdk = os.environ.get("VULKAN_SDK")
    if not sdk and os.name == "nt":
        found = sorted(glob.glob(r"C:\VulkanSDK\*"), key=lambda d: [int(x) for x in os.path.basename(d).split(".")
                                                                    if x.isdigit()])
        sdk = found[-1] if found else None
    return sdk if sdk and os.path.exists(os.path.join(sdk, "Include", "vulkan", "vulkan.h")) else None


# SDL3, for controllers other than Xbox ones (input_win32.c): the Vulkan
# SDK's SDL3.dll, loaded at start beside the program if it's there, with
# the Visual C++ runtime it needs (which Microsoft lets programs carry) and
# its license. Its headers are the SDK's too. Without them, XInput alone.
def sdl3_files():
    if not VULKAN or os.name != "nt":
        return []
    dll = os.path.join(VULKAN, "Bin", "SDL3.dll")
    if not (os.path.exists(dll) and os.path.exists(os.path.join(VULKAN, "Include", "SDL3", "SDL_gamepad.h"))):
        return []
    redist = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(vcvars()))), "Redist", "MSVC")
    crts = sorted(glob.glob(os.path.join(redist, "*", "x64", "Microsoft.VC14*.CRT", "vcruntime140.dll")),
                  key=lambda d: [int(x) for x in os.path.basename(os.path.dirname(os.path.dirname(os.path.dirname(d)))).split(".")
                                 if x.isdigit()])
    if not crts:
        return []
    return [dll, crts[-1], os.path.join(ROOT, "recomp", "assets", "sdl3_license.txt")]


def copy_sdl3(dest):
    for f in sdl3_files():
        shutil.copy2(f, os.path.join(dest, os.path.basename(f)))


# The Vulkan shaders, compiled to SPIR-V as C arrays in gen/vk_shaders.h
# when one changed (and vk_backend.c with it).
def vulkan_shaders(glslc):
    srcs = sorted(glob.glob(os.path.join(ROOT, "recomp", "gpu", "vk_shaders", "*.*")))
    out = os.path.join(GEN, "vk_shaders.h")
    if os.path.exists(out) and all(os.path.getmtime(s) <= os.path.getmtime(out) for s in srcs):
        return
    parts = ["/* Generated by tools/recomp/build.py from recomp/gpu/vk_shaders. */\n"]
    for src in srcs:
        base = os.path.basename(src)
        name = "kSpv_" + base.replace(".", "_")
        # gx.frag unoptimized: glslc would inline its 16 specialized stages
        # into 350 KB; the driver inlines what is left after specializing.
        opt = [] if base == "gx.frag" else ["-O"]
        # gx.vert and gx.frag once for each count of texture coordinates
        # passed between them (TEX_IO), name_0 to name_8.
        builds = [(f"{name}_{n}", [f"-DTEX_IO={n}"]) for n in range(9)] if base in ("gx.vert", "gx.frag") else [(name, [])]
        for out_name, defs in builds:
            code = subprocess.check_output([glslc, "--target-env=vulkan1.3", *opt, *defs, "-mfmt=c", "-o", "-", src],
                                           text=True)
            parts.append(f"static const uint32_t {out_name}[] = {code.strip()};\n")
        if len(builds) > 1:
            parts.append(f"static const uint32_t* const {name}[] = {{{', '.join(b for b, _ in builds)}}};\n")
            parts.append(f"static const size_t {name}_size[] = {{{', '.join(f'sizeof({b})' for b, _ in builds)}}};\n")
    with open(out, "w") as f:
        f.write("".join(parts))
    for o in glob.glob(os.path.join(OBJ, "**", "vk_backend.o*"), recursive=True):
        os.remove(o)


def build_msvc(common, targets, opt):
    inc = (f'/I"{os.path.join(ROOT, "recomp", "runtime")}" /I"{GEN}" /I"{os.path.join(ROOT, "src")}" '
           f'/I"{os.path.join(ROOT, "recomp", "gpu")}"')
    if VULKAN:
        inc += f' /I"{os.path.join(VULKAN, "Include")}"'
    defs = " ".join(f"/D{d}" for d in DEFINES)
    # The generated code relies on wrapping unsigned arithmetic only. The
    # sources are UTF-8 (hle_text.c's instructions in Japanese and accented
    # languages), and so are its strings, as clang has them for Android.
    flags = f"/nologo {opt} /MP /W0 /fp:precise /Zi /utf-8 {defs} {inc}"
    bat = os.path.join(OUT, "build.bat")
    objdir = OBJ
    with open(bat, "w") as f:
        f.write(f'@call "{vcvars()}" >nul 2>nul\n')

        def compile_(srcs, odir, lang):
            os.makedirs(odir, exist_ok=True)
            todo = [s for s in srcs if stale(s, os.path.join(odir, os.path.splitext(os.path.basename(s))[0] + ".obj"))]
            if todo:
                extra = "/TC" if lang == "c" else "/TP /EHsc /std:c++17"
                # The files go in a response file: a full rebuild's list is
                # longer than a cmd line, which would lose the "|| exit".
                rsp = os.path.join(odir, f"sources_{lang}.rsp")
                with open(rsp, "w") as r:
                    r.write("\n".join(f'"{s}"' for s in todo) + "\n")
                f.write(f'cl {flags} {extra} /Fd"{odir}\\\\" /Fo"{odir}\\\\" /c @"{rsp}" || exit /b 1\n')

        compile_(common, objdir, "c")
        for name, srcs in targets.items():
            tdir = os.path.join(objdir, name)
            compile_([s for s in srcs if s.endswith(".c")], tdir, "c")
            compile_([s for s in srcs if not s.endswith(".c")], tdir, "cpp")
            exe = os.path.join(OUT, name + ".exe")
            libs = " ".join(LIBS.get(name, []))
            ltcg = "/LTCG" if "/GL" in opt else ""
            f.write(f'link /nologo /DEBUG /PDBALTPATH:%%_PDB%% /MANIFEST:EMBED {ltcg} /OUT:"{exe}" "{objdir}\\*.obj" "{tdir}\\*.obj" {libs} || exit /b 1\n')
    subprocess.check_call(["cmd", "/c", bat])


# Profile-guided optimization (MSVC): the boot program linked instrumented,
# run through the park (the title, a save file, into the park and walking
# about) to see which code runs most, and linked again with that. The
# profile is kept in build/recomp/pgo and used by later builds (code that
# changed since goes without) until --pgo-train makes a new one.
def pgo_script():
    # Slowly: the instrumented program runs at about 15 fps.
    sc = [f"{t}:2 {t}.5:" for t in range(20, 141, 12)]
    t = 150
    for d in "up up+left up right up down+right up left up right up down up+left up right up".split():
        sc.append(f"{t}:{d}")
        t += 8
    return " ".join(sc)


def pgo(train):
    pgo_dir = os.path.join(OUT, "pgo")
    pgd = os.path.join(pgo_dir, "boot.pgd")
    objs = f'"{os.path.join(OBJ, "*.obj")}" "{os.path.join(OBJ, "boot", "*.obj")}"'
    libs = " ".join(LIBS["boot"])
    bat = os.path.join(pgo_dir, "link.bat")

    def link(mode, exe):
        with open(bat, "w") as f:
            f.write(f'@call "{vcvars()}" >nul 2>nul\n')
            f.write(f'link /nologo /DEBUG /PDBALTPATH:%%_PDB%% /MANIFEST:EMBED /LTCG:{mode} /PGD:"{pgd}" /OUT:"{exe}" {objs} {libs} '
                    "|| exit /b 1\n")
        subprocess.check_call(["cmd", "/c", bat])

    os.makedirs(pgo_dir, exist_ok=True)
    if train or not glob.glob(os.path.join(pgo_dir, "boot!*.pgc")):
        if not os.path.exists(DOL):
            print("pgo: no game in orig/R8AE01 to train with; linked without a profile")
            return
        for f in glob.glob(os.path.join(pgo_dir, "boot!*.pgc")):
            os.remove(f)
        exe = os.path.join(pgo_dir, "boot.exe")
        link("PGINSTRUMENT", exe)
        # The instrumented program needs the profiling runtime beside it.
        with open(bat, "w") as f:
            f.write(f'@call "{vcvars()}" >nul 2>nul\nwhere pgort140.dll\n')
        runtime = subprocess.check_output(["cmd", "/c", bat], text=True).split("\n")[0].strip()
        shutil.copy2(runtime, pgo_dir)
        shutil.copytree(os.path.join(ROOT, "recomp", "assets", "prompts"), os.path.join(pgo_dir, "prompts"),
                        dirs_exist_ok=True)
        nand = os.path.join(pgo_dir, "nand")
        shutil.rmtree(nand, ignore_errors=True)
        shutil.copytree(os.path.join(ROOT, "orig", "R8AE01", "nand"), nand)
        env = dict(os.environ, RECOMP_NAND=nand, RECOMP_SKIP_MOVIES="1", RECOMP_GX_HIDDEN="1", RECOMP_AUDIO="0",
                   RECOMP_SETTINGS=os.path.join(pgo_dir, "settings.ini"), RECOMP_PAD_SCRIPT=pgo_script())
        print("pgo: training, about 5 minutes")
        subprocess.call([exe, DOL, "290"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        shutil.rmtree(nand, ignore_errors=True)
        # Only the profile is kept: the instrumented program is ~70 MB with its symbols.
        for f in ("boot.exe", "boot.pdb", "boot.ilk"):
            if os.path.exists(os.path.join(pgo_dir, f)):
                os.remove(os.path.join(pgo_dir, f))
    link("PGOPTIMIZE", os.path.join(OUT, "boot.exe"))


def build_cc(common, targets, opt):
    inc = ["-I", os.path.join(ROOT, "recomp", "runtime"), "-I", GEN, "-I", os.path.join(ROOT, "src")]
    defs = [f"-D{d}" for d in DEFINES]
    objdir = OBJ

    def compile_(srcs, odir):
        os.makedirs(odir, exist_ok=True)
        objs = []
        for s in srcs:
            o = os.path.join(odir, os.path.basename(s) + ".o")
            if stale(s, o):
                cmd = (["cc", "-std=c99"] if s.endswith(".c") else ["c++", "-std=c++17"])
                subprocess.check_call(cmd + [opt, "-g", "-w", "-c", s, "-o", o] + inc + defs)
            objs.append(o)
        return objs

    common_objs = compile_(common, objdir)
    for name, srcs in targets.items():
        objs = compile_(srcs, os.path.join(objdir, name))
        subprocess.check_call(["c++", "-o", os.path.join(OUT, name)] + common_objs + objs + ["-lm", "-lpthread"])


# ---------------------------------------------------------------------------
# Android: libpokepark.so for arm64 with the NDK's clang, in an APK put
# together with the SDK's aapt2, d8, zipalign and apksigner (no Gradle; the
# app is a NativeActivity with one small Java class, which asks for the disc
# image; recomp/android/AndroidManifest.xml). The disc image is read with
# nod (https://github.com/encounter/nod), built here with cargo for arm64.

ANDROID_API = 30


def android_sdk():
    sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT") or \
        os.path.join(os.environ.get("LOCALAPPDATA", ""), "Android", "Sdk")
    if not os.path.isdir(sdk):
        sys.exit("android: no Android SDK (set ANDROID_HOME)")
    return sdk


def newest(paths):
    return sorted(paths, key=lambda d: [int(x) for x in os.path.basename(d).split(".") if x.isdigit()])[-1] \
        if paths else None


def android_ndk(sdk):
    ndk = os.environ.get("ANDROID_NDK_HOME") or newest(glob.glob(os.path.join(sdk, "ndk", "*")))
    if not ndk or not os.path.isdir(ndk):
        sys.exit("android: no NDK (install NDK (Side by side) in the SDK manager, or set ANDROID_NDK_HOME)")
    return ndk


# Java, for apksigner: on the PATH, JAVA_HOME, or Android Studio's own.
def java_env():
    env = dict(os.environ)
    if not shutil.which("java"):
        home = env.get("JAVA_HOME") or next((d for d in (r"C:\Program Files\Android\Android Studio\jbr",
                                                         "/Applications/Android Studio.app/Contents/jbr/Contents/Home",
                                                         "/opt/android-studio/jbr") if os.path.isdir(d)), None)
        if home:
            env["JAVA_HOME"] = home
            env["PATH"] = os.path.join(home, "bin") + os.pathsep + env.get("PATH", "")
    return env


NOD_COMMIT = "ebd80cac99b48a323200d84365e07a58cc27412d"  # nod 2.0.0-alpha.12
NOD_FEATURES = "compress-bzip2-vendored,compress-lzma-vendored,compress-zlib-vendored,compress-zstd-vendored,threading"


def android_nod(clang_dir):
    """nod's C library (nod-ffi) for arm64 Android: libnod.a and its include
    folder, fetched at NOD_COMMIT into build/recomp/nod and built with cargo
    (and the Rust target aarch64-linux-android) once."""
    src = os.path.join(OUT, "nod")
    lib = os.path.join(src, "target", "aarch64-linux-android", "release", "libnod.a")
    if not os.path.isdir(os.path.join(src, ".git")):
        subprocess.check_call(["git", "clone", "https://github.com/encounter/nod.git", src])
    head = subprocess.run(["git", "rev-parse", "HEAD"], cwd=src, capture_output=True, text=True).stdout.strip()
    if head != NOD_COMMIT:
        subprocess.check_call(["git", "fetch", "origin"], cwd=src)
        subprocess.check_call(["git", "checkout", "-q", NOD_COMMIT], cwd=src)
    if head != NOD_COMMIT or not os.path.exists(lib):
        cc = os.path.join(clang_dir, f"aarch64-linux-android{ANDROID_API}-clang" + (".cmd" if os.name == "nt" else ""))
        env = dict(os.environ, CC_aarch64_linux_android=cc, CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER=cc,
                   AR_aarch64_linux_android=os.path.join(clang_dir, "llvm-ar" + (".exe" if os.name == "nt" else "")))
        subprocess.check_call(["rustup", "target", "add", "aarch64-linux-android"])
        subprocess.check_call(["cargo", "build", "--release", "-p", "nod-ffi", "--target", "aarch64-linux-android",
                               "--no-default-features", "--features", NOD_FEATURES], cwd=src, env=env)
    return lib, os.path.join(src, "nod-ffi", "include")


def build_android(common, boot, install, public, train=False):
    # Profile-guided, as on Windows: --pgo-train makes an instrumented app
    # in android_train. Installed and played (the park, a battle, a
    # minigame), it writes pokepark.profraw to the app's own files every ten
    # seconds; llvm-profdata merge makes that into pgo/android.profdata,
    # which every later build is made with.
    import concurrent.futures
    import zipfile
    sdk = android_sdk()
    ndk = android_ndk(sdk)
    host = "windows-x86_64" if os.name == "nt" else ("darwin-x86_64" if sys.platform == "darwin" else "linux-x86_64")
    exe = ".exe" if os.name == "nt" else ""
    clang = os.path.join(ndk, "toolchains", "llvm", "prebuilt", host, "bin", "clang" + exe)
    glue = os.path.join(ndk, "sources", "android", "native_app_glue")
    tools = newest(glob.glob(os.path.join(sdk, "build-tools", "*")))
    platform = newest([p for p in glob.glob(os.path.join(sdk, "platforms", "android-*"))
                       if os.path.exists(os.path.join(p, "android.jar"))])
    if not tools or not platform:
        sys.exit("android: the SDK has no build tools or platform")
    vulkan_shaders(os.path.join(ndk, "shader-tools", host, "glslc" + exe))
    nod_lib, nod_inc = android_nod(os.path.dirname(clang))
    out = os.path.join(OUT, "android_train" if train else "android")
    profile = os.path.join(OUT, "pgo", "android.profdata")
    pgo_flags = []
    if train:
        pgo_flags = ["-fprofile-generate", "-DRECOMP_PROFILE"]
    elif os.path.exists(profile):
        pgo_flags = [f"-fprofile-use={profile}"]
        print("android: with the profile " + profile)
    objdir = os.path.join(out, "obj")
    os.makedirs(objdir, exist_ok=True)
    srcs = common + [s for s in boot if not s.endswith("_win32.c") and not s.endswith("gl_backend.c")]
    srcs.append(os.path.join(glue, "android_native_app_glue.c"))
    inc = ["-I" + os.path.join(ROOT, "recomp", d) for d in ("runtime", "gpu")] + \
          ["-I" + GEN, "-I" + os.path.join(ROOT, "src"), "-I" + glue, "-I" + nod_inc]
    defs = [f"-D{d}" for d in DEFINES if d != "RECOMP_DEBUG_MENU"] + ["-DRECOMP_VULKAN"]
    flags = [f"--target=aarch64-linux-android{ANDROID_API}", "-O2", "-fPIC", "-fvisibility=hidden", "-flto=thin", "-std=gnu11", "-w",
             "-g"] + pgo_flags + inc + defs
    shaders = os.path.join(GEN, "vk_shaders.h")

    def obj_of(s):
        return os.path.join(objdir, os.path.basename(s) + ".o")

    def needs(s):
        o = obj_of(s)
        return stale(s, o) or (not train and pgo_flags and stale(profile, o)) or \
            (s.endswith("vk_backend.c") and os.path.getmtime(shaders) > os.path.getmtime(o))

    todo = [s for s in srcs if needs(s)]
    print(f"android: compiling {len(todo)} of {len(srcs)} files")

    def compile_(s):
        r = subprocess.run([clang] + flags + ["-c", s, "-o", obj_of(s)], capture_output=True, text=True)
        return s, r

    failed = False
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count() or 4) as pool:
        for s, r in pool.map(compile_, todo):
            if r.returncode:
                failed = True
                print(f"android: {os.path.basename(s)} failed:\n{r.stderr}")
    if failed:
        sys.exit(1)
    lib = os.path.join(out, "lib", "arm64-v8a", "libpokepark.so")
    os.makedirs(os.path.dirname(lib), exist_ok=True)
    # native_app_glue's entry point is only referred to by the activity,
    # by name. 16 KB pages, as newer phones have.
    subprocess.check_call([clang, f"--target=aarch64-linux-android{ANDROID_API}", "-shared", "-flto=thin", "-O2"] + pgo_flags +
                          ["-o", lib, "-u", "ANativeActivity_onCreate", "-Wl,-z,max-page-size=16384",
                           # With a profile, NDK 30's lld crashed with a job for every core.
                           "-Wl,--thinlto-jobs=4"] +
                          [obj_of(s) for s in srcs] + [nod_lib, "-landroid", "-llog", "-laaudio", "-ljnigraphics",
                                                       "-lz", "-ldl", "-lm"])  # zlib: nod's
    # The activity's Java (PokeParkActivity.java), as classes.dex.
    java_src = sorted(glob.glob(os.path.join(ROOT, "recomp", "android", "java", "**", "*.java"), recursive=True))
    classes = os.path.join(out, "classes")
    shutil.rmtree(classes, ignore_errors=True)
    os.makedirs(classes)
    jenv = java_env()
    javac = shutil.which("javac", path=jenv["PATH"]) or "javac"
    subprocess.check_call([javac, "--release", "8", "-nowarn", "-classpath", os.path.join(platform, "android.jar"),
                           "-d", classes] + java_src, env=jenv)
    subprocess.check_call([os.path.join(tools, "d8.bat" if os.name == "nt" else "d8"), "--release", "--min-api",
                           str(ANDROID_API), "--lib", os.path.join(platform, "android.jar"), "--output", out] +
                          glob.glob(os.path.join(classes, "**", "*.class"), recursive=True), env=jenv)
    # The APK: the manifest, its resources (the launcher icon) and the
    # prompt icons (as assets), then the library, uncompressed and
    # page-aligned so it is loaded in place.
    res = os.path.join(out, "res.zip")
    subprocess.check_call([os.path.join(tools, "aapt2" + exe), "compile", "--dir",
                           os.path.join(ROOT, "recomp", "android", "res"), "-o", res])
    assets = os.path.join(out, "assets")
    shutil.rmtree(assets, ignore_errors=True)
    shutil.copytree(os.path.join(ROOT, "recomp", "assets", "prompts"), os.path.join(assets, "prompts"),
                    ignore=shutil.ignore_patterns("*.md"))
    os.makedirs(os.path.join(assets, "licenses"))
    shutil.copy2(os.path.join(ROOT, "recomp", "assets", "nod_license.txt"), os.path.join(assets, "licenses"))
    base = os.path.join(out, "base.apk")
    subprocess.check_call([os.path.join(tools, "aapt2" + exe), "link", "-o", base,
                           "--manifest", os.path.join(ROOT, "recomp", "android", "AndroidManifest.xml"),
                           "-I", os.path.join(platform, "android.jar"), "-A", assets, res] +
                          ([] if public else ["--debug-mode"]))  # debuggable: run-as, stack dumps
    # Stripped in the APK; the library with its symbols stays in lib/, for
    # reading crash backtraces (ndk-stack).
    stripped = os.path.join(out, "libpokepark.so")
    subprocess.check_call([os.path.join(os.path.dirname(clang), "llvm-strip" + exe), "--strip-debug", "-o", stripped, lib])
    full = os.path.join(out, "full.apk")
    with zipfile.ZipFile(base) as src, zipfile.ZipFile(full, "w") as z:
        for item in src.infolist():
            z.writestr(item, src.read(item.filename), compress_type=item.compress_type)
        z.write(stripped, "lib/arm64-v8a/libpokepark.so", compress_type=zipfile.ZIP_STORED)
        z.write(os.path.join(out, "classes.dex"), "classes.dex", compress_type=zipfile.ZIP_DEFLATED)
    base = full
    aligned = os.path.join(out, "aligned.apk")
    subprocess.check_call([os.path.join(tools, "zipalign" + exe), "-f", "-P", "16", "4", base, aligned])
    # Signed with the SDK's debug key, made as Android Studio would if
    # there isn't one yet.
    keystore = os.path.join(os.path.expanduser("~"), ".android", "debug.keystore")
    if not os.path.exists(keystore):
        keytool = shutil.which("keytool", path=java_env()["PATH"]) or "keytool"
        subprocess.check_call([keytool, "-genkeypair", "-keystore", keystore, "-storepass", "android", "-alias",
                               "androiddebugkey", "-keypass", "android", "-keyalg", "RSA", "-validity", "10000",
                               "-dname", "CN=Android Debug,O=Android,C=US"])
    apk = os.path.join(out, "PokePark.apk")
    signer = os.path.join(tools, "apksigner.bat" if os.name == "nt" else "apksigner")
    subprocess.check_call([signer, "sign", "--ks", keystore, "--ks-pass", "pass:android", "--out", apk, aligned],
                          env=java_env())
    print("android:", apk)
    if install:
        adb = os.path.join(sdk, "platform-tools", "adb" + exe)
        subprocess.check_call([adb, "install", "-r", apk])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", choices=sorted(TARGETS))
    ap.add_argument("--opt", default=None, help="optimization flag (default /O2 or -O2)")
    ap.add_argument("--release", action="store_true", help="whole-program optimization (MSVC /GL with /LTCG)")
    ap.add_argument("--pgo", action="store_true",
                    help="with --release: optimize the boot program with a profile of a run through the park")
    ap.add_argument("--pgo-train", action="store_true", help="with --pgo: make a new profile; with --android: an instrumented app to make one with")
    ap.add_argument("--no-trace", action="store_true",
                    help="without the trace of recent calls (RECOMP_TRACE) kept for crash reports and RECOMP_CALLS")
    ap.add_argument("--public", action="store_true",
                    help="release build without the debug settings menu, put together in Releases/")
    ap.add_argument("--dist", action="store_true",
                    help="copy the boot program, as PokePark.exe, and its files to build/recomp/dist")
    ap.add_argument("--android", action="store_true", help="the Android app (arm64), build/recomp/android/PokePark.apk")
    ap.add_argument("--install", action="store_true", help="with --android: install it on the phone with adb")
    ap.add_argument("args", nargs="*", help="extra arguments for --run")
    args = ap.parse_args()
    global OBJ
    if args.public:
        args.release = True
    if args.release:
        args.opt = "/O2 /GL" if os.name == "nt" else "-O2 -flto"
    # Objects built with other flags go elsewhere, so switching rebuilds.
    if args.opt and args.opt not in ("/O2", "-O2"):
        OBJ = os.path.join(OUT, "obj_" + "".join(ch for ch in args.opt if ch.isalnum()))
    if args.no_trace:
        DEFINES.remove("RECOMP_TRACE")
        OBJ += "_notrace"
    if args.public:
        DEFINES.remove("RECOMP_DEBUG_MENU")
        OBJ += "_public"

    global VULKAN
    VULKAN = None if args.android else vulkan_sdk()
    if VULKAN:
        DEFINES.append("RECOMP_VULKAN")
        vulkan_shaders(os.path.join(VULKAN, "Bin", "glslc.exe" if os.name == "nt" else "glslc"))
        if sdl3_files():
            DEFINES.append("RECOMP_SDL3")
        elif os.name == "nt":
            print("no SDL3 in the Vulkan SDK: controllers through XInput alone")
    elif not args.android:
        print("no Vulkan SDK: building without the Vulkan device")

    gen = sorted(glob.glob(os.path.join(GEN, "*.c")))
    if not gen:
        sys.exit("run tools/recomp/recomp.py first")
    common = gen + sorted(glob.glob(os.path.join(ROOT, "recomp", "runtime", "*.c")))
    common += sorted(glob.glob(os.path.join(ROOT, "recomp", "patches", "*.c")))
    # Headers aren't tracked; a changed header rebuilds everything.
    headers = (glob.glob(os.path.join(ROOT, "recomp", "runtime", "*.h")) + glob.glob(os.path.join(ROOT, "recomp", "gpu", "*.h")) +
               [os.path.join(GEN, "recomp_funcs.h")])
    newest = max(os.path.getmtime(h) for h in headers if os.path.exists(h))
    objs = (glob.glob(os.path.join(OUT, "android*", "obj", "*.o")) if args.android else
            glob.glob(os.path.join(OBJ, "**", "*.o*"), recursive=True))
    for o in objs:
        if os.path.getmtime(o) < newest:
            os.remove(o)
    if args.android:
        # Its settings are the Options tab's alone, as in public builds.
        build_android(common, sorted(glob.glob(os.path.join(ROOT, "recomp", "boot", "*.c")) +
                                     glob.glob(os.path.join(ROOT, "recomp", "gpu", "*.c"))), args.install, args.public, args.pgo_train)
        return
    if os.name == "nt":
        build_msvc(common, TARGETS, args.opt or "/O2")
        if args.pgo and args.release:
            pgo(args.pgo_train)
    else:
        build_cc(common, TARGETS, args.opt or "-O2")
    # The button prompt icons, beside the program (prompts.c).
    shutil.copytree(os.path.join(ROOT, "recomp", "assets", "prompts"), os.path.join(OUT, "prompts"), dirs_exist_ok=True)
    copy_sdl3(OUT)
    if args.dist:
        # Started without arguments it finds the game in an R8AE01 folder
        # beside it or above it (boot.c), so this runs in place.
        dist = os.path.join(OUT, "dist")
        os.makedirs(dist, exist_ok=True)
        shutil.copy2(os.path.join(OUT, "boot.exe"), os.path.join(dist, "PokePark.exe"))
        shutil.copytree(os.path.join(OUT, "prompts"), os.path.join(dist, "prompts"), dirs_exist_ok=True)
        copy_sdl3(dist)
        # decomp-toolkit, which the game's set-up screen extracts disc images with (import_win32.c).
        dtk = os.path.join(ROOT, "build", "tools", "dtk.exe")
        if os.path.exists(dtk):
            os.makedirs(os.path.join(dist, "tools"), exist_ok=True)
            shutil.copy2(dtk, os.path.join(dist, "tools", "dtk.exe"))
            shutil.copy2(os.path.join(ROOT, "recomp", "assets", "dtk_license.txt"), os.path.join(dist, "tools", "dtk_license.txt"))
        print("dist:", dist)
    if args.public:
        # What players download: the program, its icons, the disc reader,
        # SDL3 for controllers and a readme. Nothing of the game's.
        rel = os.path.join(ROOT, "Releases")
        os.makedirs(rel, exist_ok=True)
        for old in ("prompts", "tools"):
            shutil.rmtree(os.path.join(rel, old), ignore_errors=True)
        shutil.copy2(os.path.join(OUT, "boot.exe"), os.path.join(rel, "PokePark.exe"))
        shutil.copytree(os.path.join(ROOT, "recomp", "assets", "prompts"), os.path.join(rel, "prompts"))
        shutil.copy2(os.path.join(ROOT, "recomp", "assets", "release_readme.txt"), os.path.join(rel, "README.txt"))
        # How RecompLauncher sets the game up, starts it and shows its settings.
        shutil.copy2(os.path.join(ROOT, "recomplauncher.json"), os.path.join(rel, "recomplauncher.json"))
        copy_sdl3(rel)
        if not sdl3_files():
            print("public: no SDL3; the release reads Xbox controllers alone")
        dtk = os.path.join(ROOT, "build", "tools", "dtk.exe")
        if os.path.exists(dtk):
            os.makedirs(os.path.join(rel, "tools"))
            shutil.copy2(dtk, os.path.join(rel, "tools", "dtk.exe"))
            shutil.copy2(os.path.join(ROOT, "recomp", "assets", "dtk_license.txt"), os.path.join(rel, "tools", "dtk_license.txt"))
        else:
            print("public: no build/tools/dtk.exe; the release can't read disc images without it")
        print("public:", rel)
    if args.run:
        exe = os.path.join(OUT, args.run + (".exe" if os.name == "nt" else ""))
        sys.exit(subprocess.call([exe, DOL] + args.args))


if __name__ == "__main__":
    main()
