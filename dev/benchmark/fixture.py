"""Stage isolated game fixtures for development measurements."""

import json
import hashlib
from concurrent.futures import ThreadPoolExecutor
import struct
import os
import shutil
from pathlib import Path

from environment import PeImage, identify, sha256_file


BASE_ASSETS = ("anim", "audio", "data", "models", "movies", "text")
BASE_FILES = (
    "gta_sa.exe", "vorbisFile.dll", "vorbisHooked.dll", "vorbis.dll",
    "ogg.dll", "eax.dll", "bass.dll", "stream.ini",
)
MARKER = ".sapbench-fixture.json"
SESSION_FILES = ("samp.dll", "samp.saa", "MoonLoader.asi", "SAMPFUNCS.asi", "lua51.dll",
                 "! loadsamp.asi", "d3d9.dll", "dxvk.conf", "dsound.dll", "dsoal-aldrv.dll")
SESSION_LIBRARIES = ("sampfuncs.lua", "vector3d.lua", "moonloader.lua")


def reparse(path):
    return path.is_symlink() or getattr(path, "is_junction", lambda: False)()


def copy_tree(source, destination):
    if not source.is_dir() or reparse(source):
        raise ValueError(f"missing or redirected game asset directory: {source}")
    destination.mkdir()
    for folder, directories, files in os.walk(source, followlinks=False):
        current = Path(folder)
        relative = current.relative_to(source)
        for name in sorted(directories):
            entry = current / name
            if reparse(entry):
                raise ValueError(f"redirected asset directory: {entry}")
            (destination / relative / name).mkdir()
        for name in sorted(files):
            entry = current / name
            if reparse(entry):
                raise ValueError(f"redirected asset: {entry}")
            shutil.copyfile(entry, destination / relative / name)


def stage_boot_fixture(game_root, asi, ini, backend, destination):
    source = game_root.resolve(strict=True)
    asi = asi.resolve(strict=True)
    ini = ini.resolve(strict=True)
    destination = destination.resolve()
    if destination == source or destination.is_relative_to(source) or source.is_relative_to(destination):
        raise ValueError("the boot fixture must be a fresh directory outside the game installation")
    if not identify(source)["gta_frame_contract"]:
        raise ValueError("unsupported GTA executable")
    destination.mkdir(parents=True, exist_ok=False)
    # Keep incomplete fixtures unusable. The launcher accepts only a staging
    # marker written after all copies have completed successfully.
    for filename in BASE_FILES:
        entry = source / filename
        if entry.is_file() and not reparse(entry):
            shutil.copyfile(entry, destination / filename)
        elif filename in ("gta_sa.exe", "vorbisFile.dll", "vorbisHooked.dll"):
            raise ValueError(f"missing required base file: {entry}")
    for directory in BASE_ASSETS:
        copy_tree(source / directory, destination / directory)
    if backend != "native":
        dll = Path(backend).resolve(strict=True)
        shutil.copyfile(dll, destination / "d3d9.dll")
    shutil.copyfile(asi, destination / "SanAndreasPerformance.asi")
    shutil.copyfile(ini, destination / "SanAndreasPerformance.ini")
    marker = {
        "kind": "standalone_boot_fixture",
        "schema_version": 1,
        "source": str(source),
        "backend": "native" if backend == "native" else str(Path(backend).resolve()),
        "game_sha256": sha256_file(destination / "gta_sa.exe"),
        "asi_sha256": sha256_file(destination / "SanAndreasPerformance.asi"),
        "ini_sha256": sha256_file(destination / "SanAndreasPerformance.ini"),
        "contains_samp": False,
        "replay_validated": False,
    }
    with (destination / MARKER).open("x", encoding="utf-8") as file:
        json.dump(marker, file, indent=2)
    return marker


def copy_checked(source, destination):
    if not source.is_file() or reparse(source):
        raise ValueError(f"missing or redirected fixture file: {source}")
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, destination)


def known_dxvk_wrapper(path):
    """Recognize the recorded 32-bit DXVK D3D9 image without loading it."""
    if not path.is_file() or reparse(path) or not 0 < path.stat().st_size <= 64 * 1024 * 1024:
        return False
    try:
        content = PeImage(path).content
    except (OSError, ValueError, struct.error):
        return False
    def version_value(key):
        encoded = (key + '\0').encode('utf-16le')
        offset = content.find(encoded)
        return offset >= 0 and 'DXVK\0'.encode('utf-16le') in content[offset + len(encoded):offset + len(encoded) + 32]
    return (version_value('ProductName') and version_value('CompanyName') and b'DXVK:' in content
            and b'Direct3DCreate9\0' in content and b'Direct3DCreate9Ex\0' in content)


def session_inventory(root):
    """Hash the fixed staged dependency set, excluding the private module and entry scripts."""
    paths = [root / name for name in BASE_FILES + SESSION_FILES]
    for folder in BASE_ASSETS + ("SAMP", "moonloader/lib/samp"):
        paths.extend(path for path in (root / folder).rglob("*") if path.is_file())
    paths.extend(root / "moonloader/lib" / name for name in SESSION_LIBRARIES)
    paths.extend(root / "moonloader/lib" / name for name in ("sapbench_tape.lua", "sapbench_events.lua"))
    entries = [{"path": path.relative_to(root).as_posix(), "sha256": sha256_file(path)}
               for path in sorted(paths) if path.is_file() and not reparse(path)]
    return hashlib.sha256(json.dumps(entries, sort_keys=True).encode("utf-8")).hexdigest()


def stage_session_fixture(game_root, asi, ini, destination, kind, lua_root=None):
    if kind not in ("record", "replay"):
        raise ValueError("unsupported session fixture")
    source = game_root.resolve(strict=True)
    destination = destination.resolve()
    if destination == source or destination.is_relative_to(source) or source.is_relative_to(destination):
        raise ValueError("session fixture must be a fresh directory outside the selected installation")
    contracts = identify(source)
    if not contracts["gta_frame_contract"] or not contracts["samp_present"]:
        raise ValueError("unsupported GTA executable or missing SA-MP client")
    lua_root = lua_root or Path(__file__).parent / "lua"
    destination.mkdir(parents=True, exist_ok=False)
    asi_file = "! 000 SAPBench.asi" if kind == "replay" else "SanAndreasPerformance.asi"
    ini_file = "! 000 SAPBench.ini" if kind == "replay" else "SanAndreasPerformance.ini"
    copy_checked(asi, destination / asi_file)
    copy_checked(ini, destination / ini_file)
    required = {"gta_sa.exe", "vorbisFile.dll", "vorbisHooked.dll", "samp.dll", "samp.saa",
                "MoonLoader.asi", "SAMPFUNCS.asi", "lua51.dll", "! loadsamp.asi"}
    for name in BASE_FILES + SESSION_FILES:
        if name in required or (source / name).is_file():
            copy_checked(source / name, destination / name)
    for folder in BASE_ASSETS + ("SAMP", "moonloader/lib/samp"):
        (destination / folder).parent.mkdir(parents=True, exist_ok=True)
        copy_tree(source / folder, destination / folder)
    for name in SESSION_LIBRARIES:
        copy_checked(source / "moonloader/lib" / name, destination / "moonloader/lib" / name)
    for name in ("sapbench_tape.lua", "sapbench_events.lua"):
        copy_checked(lua_root / name, destination / "moonloader/lib" / name)
    if kind == "record":
        entry = "sapbench_record.lua"
    else:
        entry = "sapbench_play.lua"
        for name in ("sapbench_player.lua", "sapbench_local_client.lua"):
            copy_checked(lua_root / name, destination / "moonloader/lib" / name)
    copy_checked(lua_root / entry, destination / "moonloader" / entry)
    marker = {
        "schema_version": 1,
        "kind": f"session_{kind}_fixture",
        "source": str(source),
        "dependency_sha256": session_inventory(destination),
        "asi_file": asi_file,
        "ini_file": ini_file,
        "asi_sha256": sha256_file(destination / asi_file),
        "ini_sha256": sha256_file(destination / ini_file),
        "entry_sha256": sha256_file(destination / "moonloader" / entry),
        "player_modules": {name: sha256_file(destination / "moonloader/lib" / name)
                           for name in ("sapbench_player.lua", "sapbench_local_client.lua")} if kind == "replay" else {},
        "excluded": ["third-party scripts and plugins", "modloader overrides", "user profiles", "account data"],
        "coverage": "minimal_game_and_client_dependencies",
        "selected_installation_equivalent": False,
        "runtime_verified": False,
        "replay_validated": False,
    }
    with (destination / MARKER).open("x", encoding="utf-8") as file:
        json.dump(marker, file, indent=2)
    return marker

# Full staging deliberately retains static third-party content while excluding
# known persistent user, account and browser state. Unknown files are reported.
FULL_ROOTS = set(BASE_ASSETS) | {"cef", "cleo", "modloader", "moonloader", "samp", "sampfuncs", "scripts"}
VOLATILE = {".log", ".tmp", ".dmp", ".cache", ".bak", ".csv", ".db", ".sqlite", ".sqlite3", ".id0", ".id1", ".id2", ".nam", ".til"}
PRIVATE_NAMES = {"cache", "logs", "screenshots", "profile", "profiles", ".profiles", "user data", "userdata", "cookies", "local storage", "session storage", "crashdumps", "config_backup", "login data", "history", "code cache", "gpucache", "network"}
SENSITIVE_NAMES = ("account", "password", "servpass", "cookie", "credential", "auth", "sessionstore", "chatlog", "chat_messages", "personal_")
ROOT_STATIC = {".exe", ".dll", ".asi", ".ini", ".cfg", ".conf", ".saa", ".fx", ".json", ".bin", ".dat", ".zip"}
CONFIG_SUFFIXES = {".ini", ".cfg", ".conf", ".json", ".xml", ".toml", ".yaml", ".yml"}
# Native GTA configuration-format assets are gameplay inputs, not application
# account settings. Keep the exception to exact recognizable stock paths.
GTA_GAMEPLAY_CONFIGS = {"data/handling.cfg", "data/stream.ini", "stream.ini",
                        "data/carcols.cfg", "data/default.cfg", "data/weapon.cfg", "data/surface.cfg"}


def stock_gameplay_config(relative):
    return relative.as_posix().casefold() in GTA_GAMEPLAY_CONFIGS


def static_exclusion(relative):
    name = relative.name.casefold()
    suffix = relative.suffix.casefold()
    if name in PRIVATE_NAMES or any(term in name for term in SENSITIVE_NAMES):
        return "private_or_account_data"
    if name.startswith(("sapbench_", "sapbenchrecord.")) or name in {"sanandreasperformance.asi", "sanandreasperformance.ini", "! 000 sapbench.asi", "! 000 sapbench.ini"}:
        return "benchmark_module_replaced"
    if suffix in VOLATILE or "cache" in name or name.endswith((".old", ".dump")):
        return "volatile_output"
    if "anticheat" in name.replace("_", "").replace("-", ""):
        return "security_related_component_excluded"
    if len(relative.parts) == 1 and suffix not in ROOT_STATIC and name != "version":
        return "unclassified_root_file"
    return None


def config_contains_account_data(path):
    """Never retain config contents or matched values in a staging report."""
    import re
    if path.stat().st_size > 1024 * 1024:
        return True
    raw = path.read_bytes()
    try:
        contents = raw.decode("utf-8-sig")
    except UnicodeError:
        try:
            contents = raw.decode("cp1251")
        except UnicodeError:
            return True
    if "\0" in contents:
        return True
    return re.search(r"(?im)^\s*[\"']?(?:[^\n:=\"']*?(?:password|passwd|secret|token|cookie|credential|account|nickname|user_?name|login|auth|server_?ip))[^\n:=\"']*[\"']?\s*[:=]", contents) is not None


def build_full_inventory(root, paths):
    def describe(name):
        path = root / name
        if not path.is_file() or reparse(path):
            raise ValueError(f"missing or redirected full fixture dependency: {name}")
        return {"path": name, "sha256": sha256_file(path)}

    # Keep manifest ordering deterministic. Read independent files in parallel.
    with ThreadPoolExecutor(max_workers=4) as workers:
        entries = list(workers.map(describe, sorted(paths, key=str.casefold)))
    digest = hashlib.sha256(json.dumps(entries, sort_keys=True).encode("utf-8")).hexdigest()
    return digest, entries


def full_source_files(source):
    copied, exclusions = [], []
    roots = {item.casefold() for item in FULL_ROOTS}
    for item in os.environ.get("SAP_BENCH_ASSET_DIRS", "").split(";"):
        name = item.strip().casefold()
        if not name:
            continue
        if name in {".", ".."} or any(ch in name for ch in "/\\:") or name in PRIVATE_NAMES or any(term in name for term in SENSITIVE_NAMES):
            raise ValueError("SAP_BENCH_ASSET_DIRS requires ordinary asset directory names")
        roots.add(name)
    for folder, directories, files in os.walk(source, followlinks=False):
        current = Path(folder)
        for name in sorted(directories):
            entry = current / name
            relative = entry.relative_to(source)
            reason = static_exclusion(relative) if len(relative.parts) > 1 else None
            if len(relative.parts) == 1 and name.casefold() not in roots:
                reason = "unclassified_root_directory"
            if reparse(entry):
                reason = "redirected_directory"
            if reason:
                exclusions.append({"path": relative.as_posix(), "reason": reason})
                directories.remove(name)
        for name in sorted(files):
            entry = current / name
            relative = entry.relative_to(source)
            reason = static_exclusion(relative)
            if reparse(entry):
                reason = "redirected_file"
            if (not reason and entry.suffix.casefold() in CONFIG_SUFFIXES and not stock_gameplay_config(relative)
                    and config_contains_account_data(entry)):
                reason = "account_or_unclassified_configuration"
            if reason:
                exclusions.append({"path": relative.as_posix(), "reason": reason})
            else:
                copied.append(relative.as_posix())
    return copied, exclusions


def recycle_root(source, destination):
    """Consume only a completed sibling replay explicitly named by the caller."""
    tag = os.environ.get("SAP_BENCH_RECYCLE", "")
    if not tag:
        return None
    if not tag.isascii() or not all(c.isalnum() or c in "-_" for c in tag):
        raise ValueError("SAP_BENCH_RECYCLE must be a sibling run name")
    run = destination.parent.parent / tag
    old = run / "fixture"
    if (old == destination or reparse(run) or reparse(old) or old.resolve(strict=True) != old
            or source == old or source.is_relative_to(old) or old.is_relative_to(source)):
        raise ValueError("unsafe replay donor")
    marker = json.loads((old / MARKER).read_text(encoding="utf-8"))
    plan = json.loads((run / "replay-plan.json").read_text(encoding="utf-8"))
    report = json.loads((run / "run-report.json").read_text(encoding="utf-8"))
    if (marker.get("kind") != "session_replay_fixture" or marker.get("source") != str(source)
            or plan.get("fixture") != str(old) or plan.get("fixture_marker") != marker
            or report.get("kind") != "replay_run" or report.get("directory") != str(run)):
        raise ValueError("expected a completed full replay from the same installation")
    return old, {row["path"] for row in marker["dependency_files"]}


def transfer_asset(donor, relative, target):
    if not donor:
        return False
    root, names = donor
    rel = Path(relative)
    if (relative not in names or rel.is_absolute() or rel.drive or ".." in rel.parts
            or rel.parts[0].casefold() not in ("audio", "models", "anim")
            or rel.suffix.casefold() not in ("", ".img", ".txd")):
        return False
    asset = root / rel
    if not asset.is_file() or asset.stat().st_size < 1024 * 1024:
        return False
    if (asset.resolve(strict=True) != asset or reparse(asset) or asset.stat().st_nlink != 1
            or any(reparse(parent) for parent in asset.parents if parent.is_relative_to(root))):
        raise ValueError("redirected or shared replay asset")
    target.parent.mkdir(parents=True, exist_ok=True)
    if target.exists() or target.parent.resolve(strict=True) != target.parent:
        raise ValueError("unexpected replay asset destination")
    # Same-volume rename only. There are no hardlinks to a live game or another run.
    asset.rename(target)
    return True


def stage_full_fixture(game_root, asi, ini, destination, kind, lua_root=None, backend_override=None):
    if kind not in {"record", "replay"}:
        raise ValueError("unsupported fixture kind")
    source = game_root.resolve(strict=True)
    destination = destination.resolve()
    if source == destination or source.is_relative_to(destination) or destination.is_relative_to(source):
        raise ValueError("full fixture must be separate from selected installation")
    if not identify(source)["gta_frame_contract"] or not (source / "samp.dll").is_file():
        raise ValueError("unsupported selected game")
    if backend_override is not None:
        if (kind != "replay" or backend_override.get("mode") != "native" or backend_override.get("omitted_file") != "d3d9.dll"
                or backend_override.get("recorded_identity") != "DXVK" or not known_dxvk_wrapper(source / "d3d9.dll")
                or sha256_file(source / "d3d9.dll") != backend_override.get("recorded_wrapper_sha256")):
            raise ValueError("native replay override requires the verified recorded DXVK image")
    lua_root = lua_root or Path(__file__).parent / "lua"
    destination.mkdir(parents=True, exist_ok=False)
    asi_file = "! 000 SAPBench.asi" if kind == "replay" else "scripts/SanAndreasPerformance.asi"
    ini_file = "! 000 SAPBench.ini" if kind == "replay" else "scripts/SanAndreasPerformance.ini"
    copy_checked(asi, destination / asi_file)
    copy_checked(ini, destination / ini_file)
    copied, exclusions = full_source_files(source)
    if backend_override:
        wrappers = [path for path in copied if path.casefold() == "d3d9.dll"]
        if len(wrappers) != 1:
            raise ValueError("expected a single recorded root DXVK wrapper")
        copied.remove(wrappers[0])
        exclusions.append({"path": wrappers[0], "reason": "recorded_dxvk_wrapper_omitted_for_native_backend"})
    donor = recycle_root(source, destination) if kind == "replay" else None
    def stage_one(relative):
        if not transfer_asset(donor, relative, destination / relative):
            copy_checked(source / relative, destination / relative)
    if donor:
        with ThreadPoolExecutor(max_workers=6) as workers:
            list(workers.map(stage_one, copied))
    else:
        for relative in copied:
            stage_one(relative)
    for name in ("sapbench_tape.lua", "sapbench_events.lua"):
        relative = f"moonloader/lib/{name}"
        copy_checked(lua_root / name, destination / relative)
        copied.append(relative)
    entry = "sapbench_record.lua" if kind == "record" else "sapbench_play.lua"
    player_modules = {}
    if kind == "replay":
        for name in ("sapbench_player.lua", "sapbench_local_client.lua"):
            copy_checked(lua_root / name, destination / "moonloader/lib" / name)
            player_modules[name] = sha256_file(destination / "moonloader/lib" / name)
    copy_checked(lua_root / entry, destination / "moonloader" / entry)
    inventory, entries = build_full_inventory(destination, copied)
    marker = {
        "kind": f"session_{kind}_fixture", "schema_version": 1, "source": str(source),
        "coverage": "selected_static_installation", "selected_installation_equivalent": False,
        "dependency_sha256": inventory, "dependency_files": entries, "exclusions": exclusions,
        "asi_file": asi_file, "ini_file": ini_file, "asi_sha256": sha256_file(destination / asi_file),
        "ini_sha256": sha256_file(destination / ini_file), "entry_sha256": sha256_file(destination / "moonloader" / entry),
        "player_modules": player_modules, "runtime_verified": False, "replay_validated": False,
    }
    if backend_override:
        marker["backend_override"] = backend_override
    with (destination / MARKER).open("x", encoding="utf-8") as file:
        json.dump(marker, file, indent=2)
    return marker
