#!/usr/bin/env python3

import argparse
from pathlib import Path
import re

import yaml
from mako.template import Template

SCRIPT_DIR = Path(__file__).resolve().parent
PROFILE = re.compile(r"[a-z][a-z0-9_]{0,63}\Z")
QUALIFIED_NAME = re.compile(
    r"[A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)+\Z"
)
CATEGORY = re.compile(r"[A-Z][A-Z0-9_]*\Z")


class UniqueKeyLoader(yaml.SafeLoader):
    """Do not silently discard duplicate YAML keys before validation."""

    def construct_mapping(self, node, deep=False):
        mapping = {}
        for key_node, value_node in node.value:
            key = self.construct_object(key_node, deep=deep)
            if not isinstance(key, str) or key in mapping:
                raise ValueError(f"invalid or duplicate YAML key: {key!r}")
            mapping[key] = self.construct_object(value_node, deep=deep)
        return mapping


def read_yaml(path):
    with Path(path).open() as stream:
        return yaml.load(stream, Loader=UniqueKeyLoader)


def load_dump_types(paths):
    """Merge public type mappings in input order, without overriding defaults."""
    result = []
    seen = set()
    for path in paths:
        entries = read_yaml(path)
        if entries is None:
            entries = []
        if not isinstance(entries, list):
            raise ValueError(f"{path}: dump types must be a list of mappings")
        for entry in entries:
            if not isinstance(entry, dict) or len(entry) != 1:
                raise ValueError(
                    f"{path}: each dump type needs exactly one mapping"
                )
            name, values = next(iter(entry.items()))
            if not QUALIFIED_NAME.fullmatch(name) or name in seen:
                raise ValueError(
                    f"{path}: invalid or duplicate dump type: {name!r}"
                )
            if (
                not isinstance(values, list)
                or len(values) != 2
                or not all(isinstance(value, str) for value in values)
                or not PROFILE.fullmatch(values[0])
                or not CATEGORY.fullmatch(values[1])
            ):
                raise ValueError(
                    f"{path}: {name}: expected [profile, CATEGORY]"
                )
            seen.add(name)
            result.append(entry)
    return result


def load_error_types(path):
    errors = read_yaml(path)
    if errors is None:
        return {}
    if not isinstance(errors, dict):
        raise ValueError(f"{path}: error types must be a mapping")
    seen = set()
    for profile, names in errors.items():
        if not PROFILE.fullmatch(profile) or not isinstance(names, list):
            raise ValueError(f"{path}: invalid error profile: {profile!r}")
        for name in names:
            if (
                not isinstance(name, str)
                or not QUALIFIED_NAME.fullmatch(name)
                or name in seen
            ):
                raise ValueError(
                    f"{path}: invalid or duplicate error: {name!r}"
                )
            seen.add(name)
    return errors


def main():
    parser = argparse.ArgumentParser(
        description="Dump type map code generator"
    )
    parser.add_argument(
        "-i",
        "--input_dump_type_yaml",
        action="append",
        help="dump type YAML file; repeat to add mappings to the first input",
    )
    parser.add_argument(
        "-j",
        "--input_error_type_yaml",
        default=SCRIPT_DIR / "example_errors_watch.yaml",
        help="input error type YAML file to parse",
    )
    parser.add_argument(
        "-t", "--template", default=SCRIPT_DIR / "dump_types.cpp.mako"
    )
    parser.add_argument("-o", "--output_file", default="output.cpp")
    args = parser.parse_args()
    try:
        dump_types = load_dump_types(
            args.input_dump_type_yaml or [SCRIPT_DIR / "example_dump_types.yaml"]
        )
        error_types = load_error_types(args.input_error_type_yaml)
        rendered = Template(filename=str(Path(args.template).resolve())).render(
            DUMP_TYPE_TABLE=dump_types,
            ERROR_TYPE_DICT=error_types,
        )
    except (OSError, ValueError, yaml.YAMLError) as error:
        parser.error(str(error))
    Path(args.output_file).write_text(rendered)


if __name__ == "__main__":
    main()
