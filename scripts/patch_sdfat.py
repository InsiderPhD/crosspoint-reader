"""
PlatformIO post: script: apply CrossPoint's SdFat patches via `git apply`.

The patches in `scripts/sdfat_patches/` target SdFat 2.3.1 only (see each
file's header for the full reasoning):

  0001  FsCache: invalidate the sector cache after a failed read (upstream
        crosspoint-reader PR #3685).
  0002  SdFatConfig: let -DUSE_SEPARATE_FAT_CACHE=1 override the ARM-only
        default (PR #3685).
  0003  FatPartition.h: sync the FAT cache before the data cache, so a power
        cut can only leak clusters, never cross-link files. Also carries the
        header half of 0004 (two members, fsInfoSync() in cacheSync()).
  0004  FatPartition.cpp: the free-cluster search keeps moving forward after
        a delete (PR #3969) and, ours via Witchhunt, starts at FAT32's FSInfo
        next-free hint on mount and writes that hint back. The first
        allocation after every wake (a mount) used to read the FAT from
        cluster 2 up to the free space: ~2,000 sector reads on a 16 GB card
        half full. progress.bin is freed and reallocated on every flush, so
        this is every page turn's write and every cache write.
  0005  FatFile: a new folder's cluster is zeroed eight sectors per write
        from a zeroed block (mkdir: 13 write commands on FAT32, 70 before).
  0006  ExFatFile: the same for exFAT (36 commands, 260 before). Our
        sections/<i/32>/ buckets make a folder per 32 spines.

0003-0006 are Witchhunt Reader's (jpirnay/witchhunt-reader, scripts/
sdfat_patches/) verbatim, with the hashes below re-derived against our
SdFat 2.3.1 copy. 0003 replaced our own earlier 0003, which lives on in
`sdfat_patches/superseded/` only so SUPERSEDED below can reverse it out of a
dependency copy patched by an older checkout (see apply_patches).

Unlike JPEGDEC, SdFat is a registry dependency of the SDK, so the script
patches only the copy that the current environment actually builds:
  * the target must live under this project's `.pio/libdeps/<env>/`
  * `library.properties` must say version 2.3.1
  * each target file must hash to the reviewed upstream or patched bytes
Any mismatch fails the build instead of compiling an unreviewed cache.
Upgrading SdFat therefore requires re-reviewing the patches and hashes.

All patches are checked before any file is changed, and already-patched
files are left untouched so incremental builds do not recompile SdFat.
"""

import hashlib
import os
from pathlib import Path
import subprocess


# Reviewed upstream and patched bytes. A dependency upgrade requires re-review.
PATCHES = (
    ("0001-invalidate-failed-cache-fill.patch", "src/common/FsCache.cpp",
     "ba4f99dd660c7c6a747b20abcf11354379aa689115d1ee1ad1cf9577706a67bb",
     "f46a551f97c674ab00c9c25385af7c370a776725f17e14502fcc357858f583da"),
    ("0002-allow-separate-fat-cache-override.patch", "src/SdFatConfig.h",
     "7889975cad262158e1623c873730210c41c55c2198830d668952b82e588ff7cc",
     "32104db82acc857b70c7fe20740afbffa9f7dee0a7c685c106febfa989fdbe77"),
    ("0003-sync-fat-cache-before-data-cache.patch", "src/FatLib/FatPartition.h",
     "fb91c81beac2779a0d4b08e886a5fefdf8062b8ad422ccec4e178ae4e88b72e5",
     "9e29bbda9fa9bb932e669bb0905ca3bb33c4f804ec23590e5845d916d0c2e79a"),
    ("0004-keep-free-cluster-search-moving-forward.patch", "src/FatLib/FatPartition.cpp",
     "36163b3dc4ee985da9a6c6fb99b635fb5b63255d35fa5b3ccc1778db1534c0fe",
     "d50ebd94f6dfc5fc1dfe90352a5bca069fe9f440f5f5b7fe489709b9fa40f6aa"),
    ("0005-zero-new-folder-cluster-fat.patch", "src/FatLib/FatFile.cpp",
     "c1757a57ea134df2aab650d2db109b7d731f66cf309e5a070a9b50667c258948",
     "ab8864911b054edd59e8eeb427a33cb4379486b55f169fa9c5b7b6409f498616"),
    ("0006-zero-new-folder-cluster-exfat.patch", "src/ExFatLib/ExFatFileWrite.cpp",
     "439e1fe566bc04c8e53962eeb8bdd91c89d5358cfff20bcf8be90c742e683ea4",
     "ad7adea85952502927ac62c1674a6e5f499efd9ae2b95000be433f231ceb0a4b"),
)

# Patches an earlier checkout applied that PATCHES has since replaced: (file under
# sdfat_patches/, target, the bytes that old patch left). A dependency copy still
# holding those bytes is reversed back to upstream first, so a checkout that moves
# across the replacement does not have to delete .pio/libdeps/<env>/SdFat by hand.
# Nothing else is accepted: any other unknown bytes still fail the build.
SUPERSEDED = (
    ("superseded/0003-sync-fat-before-data-cache.patch", "src/FatLib/FatPartition.h",
     "10d66a5d2424ed9c6919a9dc65305ebd5854170bdeea29f4b7c70f57bee929af"),
)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def is_within(path, root):
    # Path.is_relative_to() needs Python 3.9; the documented minimum is 3.8.
    try:
        path.relative_to(root)
        return True
    except ValueError:
        return False


def apply_patches(project_dir, dependency_dir):
    project = Path(project_dir).resolve()
    dependency = Path(dependency_dir).resolve()
    local_root = project / ".pio" / "libdeps"
    if not is_within(dependency, local_root):
        raise RuntimeError("SdFat must be inside this project's .pio/libdeps")
    properties = dependency / "library.properties"
    targets = [properties] + [dependency / patch[1] for patch in PATCHES + SUPERSEDED]
    for target in targets:
        if not is_within(target.resolve(), dependency) or not target.is_file():
            raise RuntimeError("Missing or escaping SdFat patch target: " + target.name)
    if "version=2.3.1" not in properties.read_text().splitlines():
        raise RuntimeError("SdFat patches require version 2.3.1")

    # Archive dependencies must not discover the enclosing application Git repo.
    process_env = {key: os.environ[key] for key in ("HOME", "PATH", "TMPDIR", "LANG") if key in os.environ}
    process_env.update(GIT_CEILING_DIRECTORIES=str(dependency.parent),
                       GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1")
    # Reviewed, hash-gated reversal of a superseded patch, before the check pass
    # below: it is the one write that may happen before every patch is validated.
    upstream_by_file = {relative: upstream for _, relative, upstream, _ in PATCHES}
    for name, relative, legacy in SUPERSEDED:
        target = dependency / relative
        if digest(target) != legacy:
            continue
        patch = project / "scripts" / "sdfat_patches" / name
        for command in (["git", "apply", "--check", "--reverse"], ["git", "apply", "--reverse"]):
            result = subprocess.run(command + [str(patch)], cwd=dependency,
                                    env=process_env, capture_output=True, text=True)
            if result.returncode:
                raise RuntimeError("Superseded SdFat patch does not reverse: " + name + "\n" + result.stderr)
        if digest(target) != upstream_by_file[relative]:
            raise RuntimeError("Reversing superseded SdFat patch left unexpected bytes: " + relative)
        print("Reversed superseded SdFat patch: " + patch.name)

    pending = []
    for name, relative, upstream, patched in PATCHES:
        target = dependency / relative
        current = digest(target)
        if current not in (upstream, patched):
            raise RuntimeError("Unrecognized SdFat source: " + relative)
        patch = project / "scripts" / "sdfat_patches" / name
        # Validate the entire set before changing any dependency files.
        command = ["git", "apply", "--check"]
        if current == patched:
            command.append("--reverse")
        result = subprocess.run(command + [str(patch)], cwd=dependency,
                                env=process_env, capture_output=True, text=True)
        if result.returncode:
            raise RuntimeError("SdFat patch does not apply: " + name + "\n" + result.stderr)
        if current == upstream:
            pending.append((patch, target, patched))
    for patch, target, expected in pending:
        subprocess.run(["git", "apply", str(patch)], cwd=dependency, env=process_env, check=True)
        if digest(target) != expected:
            raise RuntimeError("Unexpected patched SdFat source: " + target.name)
        print("Applied SdFat patch: " + patch.name)


def patch_selected_dependency(env):
    # PioArduino's SDK-only pass clears lib_deps; the later app pass resolves them.
    if env.get("ARDUINO_LIB_COMPILE_FLAG") == "Build":
        return
    # A post: script sees the resolved library builders on the first build too.
    selected = [builder for builder in env.GetLibBuilders()
                if builder.name == "SdFat" and builder.is_dependent]
    if len(selected) != 1:
        raise RuntimeError("Expected exactly one selected SdFat dependency")
    dependency = Path(selected[0].path).resolve()
    environment_root = Path(env.subst("$PROJECT_LIBDEPS_DIR")) / env["PIOENV"]
    if not is_within(dependency, environment_root.resolve()):
        raise RuntimeError("SdFat is outside the selected environment's dependencies")
    apply_patches(env["PROJECT_DIR"], dependency)


if "Import" in globals():
    Import("env")  # noqa: F821 -- supplied by SCons
    patch_selected_dependency(env)  # noqa: F821
