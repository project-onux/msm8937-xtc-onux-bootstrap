#!/usr/bin/env python3
from __future__ import annotations

import os
from pathlib import Path
import sys

SCRIPT_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(SCRIPT_DIR))

from kconfiglib import load_kconfig_with_values, save_config


def clear_screen() -> None:
    os.system("clear")


def format_value(value: str, sym_type: str) -> str:
    if sym_type == "bool":
        return "Y" if value == "y" else "N"
    return value


def edit_symbol(symbol) -> None:
    if symbol.sym_type == "bool":
        while True:
            choice = input(f"{symbol.name} [{format_value(symbol.value, symbol.sym_type)}] (y/n): ").strip().lower()
            if not choice:
                return
            if choice in {"y", "yes", "1"}:
                symbol.value = "y"
                return
            if choice in {"n", "no", "0"}:
                symbol.value = "n"
                return
            print("Please enter y or n.")
    else:
        current = symbol.value
        value = input(f'{symbol.name} [{current}]: ')
        if value == "":
            symbol.value = current
            return
        symbol.value = value


def main() -> int:
    if len(sys.argv) != 5:
        print(f"usage: {Path(sys.argv[0]).name} <Kconfig> <.config> <auto.conf> <autoconf.h>", file=sys.stderr)
        return 2

    kconfig_path, config_path, auto_conf_path, autoconf_h_path = sys.argv[1:]
    symbols = load_kconfig_with_values(kconfig_path, config_path)

    while True:
        clear_screen()
        print("Onux Bootstrap Configuration")
        print("============================")
        print("")
        for index, symbol in enumerate(symbols, start=1):
            print(f"{index:2d}. {symbol.name:<10} {format_value(symbol.value, symbol.sym_type)}")
            if symbol.prompt:
                print(f"    {symbol.prompt}")
        print("")
        print("Select a number to edit, 's' to save, or 'q' to quit without saving.")
        choice = input("> ").strip().lower()

        if choice == "s":
            save_config(symbols, config_path, auto_conf_path, autoconf_h_path)
            print(f"Saved {config_path}")
            return 0
        if choice == "q":
            return 0
        if not choice.isdigit():
            continue

        index = int(choice)
        if 1 <= index <= len(symbols):
            edit_symbol(symbols[index - 1])


if __name__ == "__main__":
    raise SystemExit(main())
