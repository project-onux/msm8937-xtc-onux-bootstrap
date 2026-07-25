#!/usr/bin/env python3
from __future__ import annotations

import argparse
from pathlib import Path
import sys

SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

from kconfiglib import load_kconfig_with_values, parse_kconfig, save_config


def run(mode: str, kconfig_path: str, config_path: str, auto_conf_path: str, autoconf_h_path: str) -> int:
    if mode == "defconfig":
        symbols = parse_kconfig(kconfig_path)
        for symbol in symbols:
            symbol.value = symbol.default
    else:
        symbols = load_kconfig_with_values(kconfig_path, config_path)

    save_config(symbols, config_path, auto_conf_path, autoconf_h_path)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--defconfig", action="store_true")
    group.add_argument("--olddefconfig", action="store_true")
    group.add_argument("--sync", action="store_true")
    parser.add_argument("kconfig")
    parser.add_argument("config")
    parser.add_argument("auto_conf")
    parser.add_argument("autoconf_h")
    args = parser.parse_args()

    mode = "defconfig" if args.defconfig else "olddefconfig"
    if args.sync:
        mode = "sync"
    return run(mode, args.kconfig, args.config, args.auto_conf, args.autoconf_h)


if __name__ == "__main__":
    raise SystemExit(main())
