#!/usr/bin/env python3

import argparse
import os
import shlex
import sys
from pathlib import Path
from collections import defaultdict, deque

PROJECT_ROOT = Path(__file__).resolve().parent.parent
KERNEL_DIR = PROJECT_ROOT / "Kernel"
APPS_DIR = PROJECT_ROOT / "Apps"
CONFIG_FILE = PROJECT_ROOT / "2k.config"
KERNEL_BUILD_DIR = KERNEL_DIR / "Build"
KERNEL_INCLUDE_DIR = KERNEL_DIR / "Include"
APPS_BUILD_DIR = APPS_DIR / "Build"


class ConfigOption:
    __slots__ = ('name', 'desc', 'default', 'depends', 'files',
                 'subsystem', 'source_dir', 'is_app')

    def __init__(self, name, desc="", default="n", depends=None,
                 files=None, subsystem="", source_dir=None, is_app=False):
        self.name = name
        self.desc = desc
        self.default = default
        self.depends = depends or []
        self.files = files or []
        self.subsystem = subsystem
        self.source_dir = source_dir
        self.is_app = is_app

    def __repr__(self):
        return f"ConfigOption({self.name}, default={self.default}, app={self.is_app})"

def parse_2k_cfg(path, is_app=False):
    options = []
    current_option = None
    current_subsystem = ""

    with open(path, encoding="utf-8") as f:
        for line_no, raw_line in enumerate(f, 1):
            line = raw_line.rstrip('\n').strip()
            if not line or line.startswith('#'):
                continue

            try:
                tokens = shlex.split(line)
            except ValueError:
                tokens = [line]

            keyword = tokens[0].lower() if tokens else ""

            if keyword == 'subsystem':
                current_subsystem = ' '.join(tokens[1:])
                continue

            if keyword.startswith('%uapp_') or keyword == '%uapp':
                if current_option:
                    options.append(current_option)
                if keyword == '%uapp':
                    if len(tokens) < 2:
                        _err(path, line_no, "%UAPP untitled")
                    opt_name = tokens[1].upper()
                else:
                    opt_name = keyword[6:].upper()
                current_option = ConfigOption(
                    name=opt_name,
                    subsystem=current_subsystem,
                    source_dir=path.parent,
                    is_app=True
                )
                continue

            if keyword == 'config':
                if current_option:
                    options.append(current_option)
                if len(tokens) < 2:
                    _err(path, line_no, "unnamed config")
                current_option = ConfigOption(
                    name=tokens[1],
                    subsystem=current_subsystem,
                    source_dir=path.parent,
                    is_app=is_app
                )
                continue

            if current_option is None:
                _err(path, line_no, "attribute outside the config/subsystem/%UAPP block")

            if keyword == 'desc':
                current_option.desc = ' '.join(tokens[1:])
            elif keyword == 'default':
                val = tokens[1].lower() if len(tokens) > 1 else "n"
                if val not in ('y', 'n'):
                    _err(path, line_no, f"'default' must be 'y' or 'n'; received '{val}'")
                current_option.default = val
            elif keyword == 'depends':
                current_option.depends = tokens[1:]
            elif keyword == 'files':
                current_option.files = tokens[1:]
            else:
                _err(path, line_no, f"unknown directive '{keyword}'")

    if current_option:
        options.append(current_option)
    return options


def scan_cfg_files(directory, exclude=None):
    if exclude is None:
        exclude = {'.git', 'Bin', 'Build', 'Tools', 'Include'}
    result = []
    if not directory.exists():
        return result
    for root, dirs, files in os.walk(directory):
        dirs[:] = [d for d in dirs if d not in exclude]
        if '2k.cfg' in files:
            result.append(Path(root) / '2k.cfg')
    return sorted(result)


def parse_2k_config(path):
    config = {}
    if not path.exists():
        return config
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith('#'):
                continue
            if '=' in line:
                key, val = line.split('=', 1)
                v = val.strip().lower()
                if v in ('y', 'n'):
                    config[key.strip()] = v
    return config

def build_graph(options):
    opt_map = {o.name: o for o in options}
    graph = defaultdict(list)
    rgraph = defaultdict(list)

    for opt in options:
        for dep in opt.depends:
            if dep not in opt_map:
                print(f"ERROR: {opt.name} depends on a non-existent option '{dep}'",
                      file=sys.stderr)
                sys.exit(1)
            graph[opt.name].append(dep)
            rgraph[dep].append(opt.name)

    return graph, rgraph, opt_map


def detect_cycles(graph):
    WHITE, GRAY, BLACK = 0, 1, 2
    all_nodes = set(graph.keys())
    for deps in graph.values():
        all_nodes.update(deps)
    color = {n: WHITE for n in all_nodes}
    cycles = []

    def dfs(node, path):
        color[node] = GRAY
        path.append(node)
        for dep in graph.get(node, []):
            if color[dep] == GRAY:
                idx = path.index(dep)
                cycles.append(path[idx:] + [dep])
            elif color[dep] == WHITE:
                dfs(dep, path)
        path.pop()
        color[node] = BLACK

    for node in list(all_nodes):
        if color[node] == WHITE:
            dfs(node, [])
    return cycles

def resolve(config, options, opt_map, auto_deps=False):
    resolved = dict(config)

    for opt in options:
        if opt.name not in resolved:
            resolved[opt.name] = opt.default

    changed = True
    while changed:
        changed = False
        for opt in options:
            if resolved.get(opt.name) != 'y':
                continue
            for dep in opt.depends:
                if resolved.get(dep) != 'y':
                    if auto_deps:
                        print(f"WARNING: {opt.name}=y requires {dep}=y, auto-enabling",
                              file=sys.stderr)
                        resolved[dep] = 'y'
                        changed = True
                    else:
                        print(f"ERROR: '{opt.name}=y' requires '{dep}=y'",
                              file=sys.stderr)
                        sys.exit(1)
    return resolved


def compute_rdeps(opt_name, rgraph):
    visited = set()
    queue = deque([opt_name])
    while queue:
        node = queue.popleft()
        for rdep in rgraph.get(node, []):
            if rdep not in visited:
                visited.add(rdep)
                queue.append(rdep)
    return visited

def generate_kernel_header(resolved, kernel_options, output_path):
    output_path.parent.mkdir(parents=True, exist_ok=True)
    lines = [
        "/* AUTO-GENERATED by Tools/2kResolve.py. DO NOT EDIT. */",
        "#pragma once",
        "",
    ]
    for opt in sorted(kernel_options, key=lambda o: o.name):
        if resolved.get(opt.name) == 'y':
            lines.append(f"#define CONFIG_{opt.name} 1")
        else:
            lines.append(f"/* #undef CONFIG_{opt.name} */")
    lines.append("")

    with open(output_path, 'w', encoding="utf-8") as f:
        f.write('\n'.join(lines))


def generate_kernel_makefile(resolved, kernel_options, output_path):
    output_path.parent.mkdir(parents=True, exist_ok=True)

    srcs = []
    for opt in kernel_options:
        if resolved.get(opt.name) == 'y':
            for fname in opt.files:
                rel = opt.source_dir.relative_to(KERNEL_DIR) / fname
                srcs.append(str(rel))

    lines = ["# AUTO-GENERATED by Tools/2kResolve.py. DO NOT EDIT.", ""]
    for opt in sorted(kernel_options, key=lambda o: o.name):
        val = resolved.get(opt.name, 'n')
        lines.append(f"CONFIG_{opt.name} := {val}")
    lines.append("")
    lines.append(f"CONFIG_SRCS := {' '.join(srcs)}")
    lines.append("")

    with open(output_path, 'w', encoding="utf-8") as f:
        f.write('\n'.join(lines))


def generate_app_makefile(resolved, app_options, output_path):
    output_path.parent.mkdir(parents=True, exist_ok=True)

    app_srcs = []
    app_binaries = []
    for opt in app_options:
        binary_name = opt.name.lower().replace('_uapp_', '')
        if resolved.get(opt.name) == 'y':
            app_binaries.append(binary_name)
            for fname in opt.files:
                rel = opt.source_dir.relative_to(APPS_DIR) / fname
                app_srcs.append(str(rel))

    lines = ["# AUTO-GENERATED by Tools/2kResolve.py. DO NOT EDIT.", ""]
    
    for opt in sorted(app_options, key=lambda o: o.name):
        val = resolved.get(opt.name, 'n')
        binary_name = opt.name.lower().replace('_uapp_', '')
        lines.append(f"APP_{binary_name.upper()} := {val}")
    lines.append("")
    
    lines.append(f"APP_BINARIES := {' '.join(app_binaries)}")
    lines.append(f"APP_SRCS := {' '.join(app_srcs)}")
    lines.append("")

    with open(output_path, 'w', encoding="utf-8") as f:
        f.write('\n'.join(lines))


def sync_config(user_config, kernel_options, app_options, output_path):
    """Обновляет 2k.config: сохраняет пользовательские выборы, добавляет новые."""
    kernel_subsystems = defaultdict(list)
    for opt in kernel_options:
        kernel_subsystems[opt.subsystem or "Kernel"].append(opt)
    
    app_subsystems = defaultdict(list)
    for opt in app_options:
        app_subsystems[opt.subsystem or "Applications"].append(opt)

    with open(output_path, 'w', encoding="utf-8") as f:
        f.write("# 2kOS Build Configuration\n")
        f.write("# AUTO-UPDATED by Tools/2kResolve.py --sync\n")
        f.write("# ============================================================================\n")
        f.write("# Kernel Subsystems\n")
        f.write("# ============================================================================\n\n")
        
        for subsystem in sorted(kernel_subsystems.keys()):
            f.write(f"# --- {subsystem} ---\n")
            for opt in kernel_subsystems[subsystem]:
                val = user_config.get(opt.name, opt.default)
                f.write(f"{opt.name}={val}\n")
            f.write("\n")
        
        f.write("# ============================================================================\n")
        f.write("# User Applications\n")
        f.write("# ============================================================================\n\n")
        
        for subsystem in sorted(app_subsystems.keys()):
            f.write(f"# --- {subsystem} ---\n")
            for opt in app_subsystems[subsystem]:
                config_key = opt.name
                val = user_config.get(config_key, opt.default)
                f.write(f"{config_key}={val}\n")
            f.write("\n")

def _err(path, line_no, msg):
    print(f"ERROR: {path}:{line_no}: {msg}", file=sys.stderr)
    sys.exit(1)


def validate_files(options):
    for opt in options:
        for fname in opt.files:
            full = opt.source_dir / fname
            if not full.exists():
                _err(opt.source_dir / "2k.cfg", 0,
                     f"{opt.name}: file not found: {full}")


def main():
    parser = argparse.ArgumentParser(description="2kOS Kernel + App Configuration Resolver")
    parser.add_argument('--auto-deps', action='store_true',
                        help='Automatically include missing dependencies')
    parser.add_argument('--rdeps', metavar='CONFIG_NAME',
                        help='Show all options that depend on CONFIG_NAME')
    parser.add_argument('--sync', action='store_true',
                        help='Update 2k.config with new options')
    parser.add_argument('--dry-run', action='store_true',
                        help='Validation only, no file generation')
    parser.add_argument('--list-apps', action='store_true',
                        help='Show the list of available applications')
    args = parser.parse_args()

    kernel_cfg_files = scan_cfg_files(KERNEL_DIR)
    kernel_options = []
    for cf in kernel_cfg_files:
        kernel_options.extend(parse_2k_cfg(cf, is_app=False))

    app_cfg_files = scan_cfg_files(APPS_DIR)
    app_options = []
    for cf in app_cfg_files:
        parsed = parse_2k_cfg(cf, is_app=True)
        for opt in parsed:
            if not opt.name.startswith('_UAPP_'):
                opt.name = f"_UAPP_{opt.name}"
        app_options.extend(parsed)

    all_options = kernel_options + app_options

    names = [o.name for o in all_options]
    dupes = {n for n in names if names.count(n) > 1}
    if dupes:
        print(f"ERROR: Duplicate option names: {dupes}", file=sys.stderr)
        sys.exit(1)

    validate_files(all_options)

    graph, rgraph, opt_map = build_graph(all_options)
    cycles = detect_cycles(graph)
    if cycles:
        for c in cycles:
            print(f"ERROR: Dependency cycle: {' -> '.join(c)}", file=sys.stderr)
        sys.exit(1)

    user_config = parse_2k_config(CONFIG_FILE)

    if args.list_apps:
        print("Available applications:")
        for opt in sorted(app_options, key=lambda o: o.name):
            val = user_config.get(opt.name, opt.default)
            status = "✓" if val == 'y' else "✗"
            print(f"  [{status}] {opt.name.lower().replace('_uapp_', ''):20s} {opt.desc}")
        return

    if args.rdeps:
        if args.rdeps not in opt_map:
            print(f"ERROR: Unknown option '{args.rdeps}'", file=sys.stderr)
            sys.exit(1)
        rdeps = compute_rdeps(args.rdeps, rgraph)
        print(f"Options that depend on {args.rdeps} (directly and transitively):")
        for rd in sorted(rdeps):
            o = opt_map[rd]
            kind = "APP" if o.is_app else "KERNEL"
            print(f"  [{kind}] {rd}: {o.desc}")
        return

    if args.sync:
        sync_config(user_config, kernel_options, app_options, CONFIG_FILE)
        print(f"{CONFIG_FILE} updated")
        return

    resolved = resolve(user_config, all_options, opt_map, auto_deps=args.auto_deps)

    if args.dry_run:
        print("Configuration resolved successfully (dry run)")
        print("\nKernel options:")
        for o in sorted(kernel_options, key=lambda x: x.name):
            v = resolved.get(o.name, 'n')
            print(f"  {o.name}={v}  # {o.desc}")
        print("\nApplication options:")
        for o in sorted(app_options, key=lambda x: x.name):
            v = resolved.get(o.name, 'n')
            print(f"  {o.name}={v}  # {o.desc}")
        return

    generate_kernel_header(resolved, kernel_options, KERNEL_INCLUDE_DIR / "AutoConfig.h")
    generate_kernel_makefile(resolved, kernel_options, KERNEL_BUILD_DIR / "AutoConfig.mk")
    generate_app_makefile(resolved, app_options, APPS_BUILD_DIR / "AppConfig.mk")

    kernel_enabled = sum(1 for o in kernel_options if resolved.get(o.name) == 'y')
    kernel_disabled = len(kernel_options) - kernel_enabled
    app_enabled = sum(1 for o in app_options if resolved.get(o.name) == 'y')
    app_disabled = len(app_options) - app_enabled
    
    print(f"AutoConfig.h, AutoConfig.mk, and AppConfig.mk have been generated.")
    print(f"  Kernel: {kernel_enabled} enabled, {kernel_disabled} disabled")
    print(f"  Apps:   {app_enabled} enabled, {app_disabled} disabled")


if __name__ == '__main__':
    main()