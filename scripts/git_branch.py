"""
PlatformIO pre-build script: inject git branch into CROSSPOINT_VERSION for
the default (dev) environment, and the freeink-sdk submodule's short commit
into FREEINK_SDK_COMMIT for every environment (shown on the About screen).

Results in a version string like:  Dev-KT-v1.2.0-dev+feature/file-list-sorting
Release environments are unaffected; they set CROSSPOINT_VERSION in the ini.
"""

import configparser
import os
import subprocess
import sys


def warn(msg):
    print(f'WARNING [git_branch.py]: {msg}', file=sys.stderr)


def get_git_branch(project_dir):
    try:
        branch = subprocess.check_output(
            ['git', 'rev-parse', '--abbrev-ref', 'HEAD'],
            text=True, stderr=subprocess.PIPE, cwd=project_dir
        ).strip()
        # Detached HEAD — show the short SHA instead
        if branch == 'HEAD':
            branch = subprocess.check_output(
                ['git', 'rev-parse', '--short', 'HEAD'],
                text=True, stderr=subprocess.PIPE, cwd=project_dir
            ).strip()
        # Strip characters that would break a C string literal
        return ''.join(c for c in branch if c not in '"\\')
    except FileNotFoundError:
        warn('git not found on PATH; branch suffix will be "unknown"')
        return 'unknown'
    except subprocess.CalledProcessError as e:
        warn(f'git command failed (exit {e.returncode}): {e.stderr.strip()}; branch suffix will be "unknown"')
        return 'unknown'
    except Exception as e:
        warn(f'Unexpected error reading git branch: {e}; branch suffix will be "unknown"')
        return 'unknown'


def get_sdk_commit(project_dir):
    """Short commit of the freeink-sdk submodule, or "unknown" (no git, no
    checkout, or a bare submodule directory)."""
    sdk_dir = os.path.join(project_dir, 'freeink-sdk')
    try:
        sha = subprocess.check_output(
            ['git', '-C', sdk_dir, 'rev-parse', '--short', 'HEAD'],
            text=True, stderr=subprocess.PIPE
        ).strip()
        sha = ''.join(c for c in sha if c.isalnum())
        return sha or 'unknown'
    except FileNotFoundError:
        warn('git not found on PATH; FREEINK_SDK_COMMIT will be "unknown"')
        return 'unknown'
    except subprocess.CalledProcessError as e:
        warn(f'git command failed (exit {e.returncode}): {e.stderr.strip()}; FREEINK_SDK_COMMIT will be "unknown"')
        return 'unknown'
    except Exception as e:
        warn(f'Unexpected error reading the SDK commit: {e}; FREEINK_SDK_COMMIT will be "unknown"')
        return 'unknown'


def get_base_version(project_dir):
    ini_path = os.path.join(project_dir, 'platformio.ini')
    if not os.path.isfile(ini_path):
        warn(f'platformio.ini not found at {ini_path}; base version will be "0.0.0"')
        return '0.0.0'
    config = configparser.ConfigParser()
    config.read(ini_path)
    if not config.has_option('crosspoint', 'version'):
        warn('No [crosspoint] version in platformio.ini; base version will be "0.0.0"')
        return '0.0.0'
    return config.get('crosspoint', 'version')


def inject_sdk_commit(env):
    # Every environment: the SDK revision is a build fact, not a dev-only label.
    project_dir = env['PROJECT_DIR']
    sdk_commit = get_sdk_commit(project_dir)

    def add_sdk_commit(build_env, node):
        # Same per-TU scoping as the version define below: only the About
        # screen names the macro, so an SDK bump rebuilds one object, not all.
        if b'FREEINK_SDK_COMMIT' not in node.srcnode().get_contents():
            return node
        commit_env = build_env.Clone()
        commit_env.Append(CPPDEFINES=[('FREEINK_SDK_COMMIT', f'\\"{sdk_commit}\\"')])
        return commit_env.Object(node)

    env.AddBuildMiddleware(add_sdk_commit)
    print(f'FreeInk SDK commit: {sdk_commit}')


def inject_version(env):
    inject_sdk_commit(env)
    # Only applies to the dev environments; release envs set the version via
    # build_flags in platformio.ini and are unaffected.
    if env['PIOENV'] not in ('default', 'heaptrace'):
        return

    project_dir = env['PROJECT_DIR']
    base_version = get_base_version(project_dir)
    branch = get_git_branch(project_dir)
    version_string = f'Dev-KT-v{base_version}-dev+{branch}'

    def add_version(build_env, node):
        # A global CPPDEFINES entry changes the command line of every object,
        # so switching branch rebuilt the whole firmware and every library.
        # Define it only for translation units that name the macro. This is a
        # textual check of the .cpp itself: CROSSPOINT_VERSION must not be used
        # from a header (none do today), or its includers would lose the define.
        if b'CROSSPOINT_VERSION' not in node.srcnode().get_contents():
            return node
        version_env = build_env.Clone()
        version_env.Append(CPPDEFINES=[('CROSSPOINT_VERSION', f'\\"{version_string}\\"')])
        return version_env.Object(node)

    # Registered from a pre: script, so library builders (which clone this env
    # afterwards) inherit it too: lib/hal and lib/HardcoverSync use the macro.
    env.AddBuildMiddleware(add_version)
    print(f'KatiePoint build version: {version_string}')


# PlatformIO/SCons entry point — Import and env are SCons builtins injected at runtime.
# When run directly with Python (e.g. for validation), a lightweight fake env is used
# so the git/version logic can be exercised without a full build.
try:
    Import('env')           # noqa: F821  # type: ignore[name-defined]
    inject_version(env)     # noqa: F821  # type: ignore[name-defined]
except NameError:
    class _Env(dict):
        def AddBuildMiddleware(self, _): pass

    _project_dir = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    inject_version(_Env({'PIOENV': 'default', 'PROJECT_DIR': _project_dir}))
