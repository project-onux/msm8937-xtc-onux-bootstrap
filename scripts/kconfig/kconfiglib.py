from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List


@dataclass
class Symbol:
    name: str
    sym_type: str
    prompt: str
    default: str
    help_text: str = ""
    value: str = ""


def _unquote(text: str) -> str:
    text = text.strip()
    if len(text) >= 2 and text[0] == '"' and text[-1] == '"':
        return text[1:-1].replace(r"\"", '"').replace(r"\\", "\\")
    return text


def _escape_string(text: str) -> str:
    return text.replace("\\", r"\\").replace('"', r"\"")


def parse_kconfig(path: str | Path) -> List[Symbol]:
    symbols: List[Symbol] = []
    current: Symbol | None = None
    in_help = False
    help_lines: List[str] = []

    for raw_line in Path(path).read_text(encoding="utf-8").splitlines():
        stripped = raw_line.strip()
        if not stripped:
            if in_help and help_lines:
                help_lines.append("")
            continue

        if stripped.startswith("#"):
            continue

        if stripped == "endmenu" or stripped.startswith("menu "):
            in_help = False
            continue

        if stripped.startswith("config "):
            if current is not None:
                current.help_text = "\n".join(help_lines).strip()
                if not current.value:
                    current.value = current.default
                symbols.append(current)
            current = Symbol(name=stripped.split()[1], sym_type="", prompt="", default="", value="")
            in_help = False
            help_lines = []
            continue

        if current is None:
            continue

        if stripped == "help":
            in_help = True
            help_lines = []
            continue

        if in_help:
            if raw_line.startswith(" ") or raw_line.startswith("\t"):
                help_lines.append(stripped)
                continue
            current.help_text = "\n".join(help_lines).strip()
            in_help = False

        if stripped.startswith("bool "):
            current.sym_type = "bool"
            current.prompt = _unquote(stripped[5:])
            if not current.default:
                current.default = "n"
            continue

        if stripped.startswith("string "):
            current.sym_type = "string"
            current.prompt = _unquote(stripped[7:])
            if not current.default:
                current.default = ""
            continue

        if stripped.startswith("default "):
            current.default = _unquote(stripped[8:])
            if current.sym_type == "bool" and current.default not in {"y", "n"}:
                current.default = "y" if current.default.lower() in {"1", "true", "yes"} else "n"
            continue

    if current is not None:
        current.help_text = "\n".join(help_lines).strip()
        if not current.value:
            current.value = current.default
        symbols.append(current)

    return symbols


def load_config(symbols: List[Symbol], path: str | Path) -> None:
    config_path = Path(path)
    values: Dict[str, str] = {}
    if config_path.exists():
        for line in config_path.read_text(encoding="utf-8").splitlines():
            stripped = line.strip()
            if stripped.startswith("CONFIG_") and "=" in stripped:
                key, value = stripped.split("=", 1)
                values[key[7:]] = _unquote(value)
            elif stripped.startswith("# CONFIG_") and stripped.endswith("is not set"):
                name = stripped[len("# CONFIG_") : -len(" is not set")]
                values[name] = "n"

    for symbol in symbols:
        value = values.get(symbol.name, symbol.default)
        if symbol.sym_type == "bool":
            symbol.value = "y" if value == "y" else "n"
        else:
            symbol.value = value


def save_config(symbols: List[Symbol], config_path: str | Path, auto_conf_path: str | Path, autoconf_h_path: str | Path) -> None:
    config_file = Path(config_path)
    auto_conf_file = Path(auto_conf_path)
    autoconf_h_file = Path(autoconf_h_path)

    config_file.parent.mkdir(parents=True, exist_ok=True)
    auto_conf_file.parent.mkdir(parents=True, exist_ok=True)
    autoconf_h_file.parent.mkdir(parents=True, exist_ok=True)

    config_lines: List[str] = ["# Auto-generated. Do not edit by hand unless you know what you are doing.", ""]
    auto_conf_lines: List[str] = ["# Auto-generated. Included by Makefile.", ""]
    autoconf_lines: List[str] = [
        "/* Auto-generated. */",
        "#ifndef ONUX_AUTOCONF_H",
        "#define ONUX_AUTOCONF_H",
        "",
    ]

    for symbol in symbols:
        full_name = f"CONFIG_{symbol.name}"
        if symbol.sym_type == "bool":
            enabled = symbol.value == "y"
            if enabled:
                config_lines.append(f"{full_name}=y")
                auto_conf_lines.append(f"{full_name}=y")
                autoconf_lines.append(f"#define {full_name} 1")
            else:
                config_lines.append(f"# {full_name} is not set")
                autoconf_lines.append(f"# {full_name} is not set")
                autoconf_lines.append(f"#define {full_name} 0")
        else:
            escaped = _escape_string(symbol.value)
            config_lines.append(f'{full_name}="{escaped}"')
            auto_conf_lines.append(f'{full_name}="{escaped}"')
            autoconf_lines.append(f'#define {full_name} "{escaped}"')

    config_lines.append("")
    auto_conf_lines.append("")
    autoconf_lines.extend(["", "#endif"])

    config_file.write_text("\n".join(config_lines), encoding="utf-8")
    auto_conf_file.write_text("\n".join(auto_conf_lines), encoding="utf-8")
    autoconf_h_file.write_text("\n".join(autoconf_lines) + "\n", encoding="utf-8")


def load_kconfig_with_values(kconfig_path: str | Path, config_path: str | Path) -> List[Symbol]:
    symbols = parse_kconfig(kconfig_path)
    load_config(symbols, config_path)
    return symbols
