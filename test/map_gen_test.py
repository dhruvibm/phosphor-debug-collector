#!/usr/bin/env python3
"""Validate declarative inputs through the production map generator."""

import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("map_gen", ROOT / "map_gen.py")
map_gen = importlib.util.module_from_spec(spec)
spec.loader.exec_module(map_gen)


class MapGenTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def yaml(self, name, content):
        path = self.root / name
        path.write_text(content)
        return path

    def mapping(self, name="Example", profile="example", category="BMC_DUMP"):
        return (
            f"- xyz.openbmc_project.Dump.Create.DumpType.{name}:\n"
            f"      - {profile}\n      - {category}\n"
        )

    def test_additional_input_preserves_default_order(self):
        extra = self.yaml("extra.yaml", self.mapping())
        defaults = map_gen.load_dump_types([ROOT / "example_dump_types.yaml"])
        merged = map_gen.load_dump_types(
            [ROOT / "example_dump_types.yaml", extra]
        )
        self.assertEqual(merged[:-1], defaults)
        self.assertEqual(
            merged[-1],
            {
                "xyz.openbmc_project.Dump.Create.DumpType.Example": [
                    "example",
                    "BMC_DUMP",
                ]
            },
        )

    def test_duplicate_public_type_across_inputs_is_rejected(self):
        extra = self.yaml("extra.yaml", self.mapping("UserRequested"))
        with self.assertRaises(ValueError):
            map_gen.load_dump_types([ROOT / "example_dump_types.yaml", extra])

    def test_duplicate_yaml_keys_are_rejected(self):
        extra = self.yaml(
            "extra.yaml",
            "- x.y: [example, BMC_DUMP]\n  x.y: [other, BMC_DUMP]\n",
        )
        with self.assertRaises(ValueError):
            map_gen.load_dump_types([extra])

    def test_invalid_profile_or_category_is_rejected(self):
        for profile, category in (
            ("../escape", "BMC_DUMP"),
            ("BadCase", "BMC_DUMP"),
            ("example", 'BMC_DUMP"'),
            ("example", "[BMC_DUMP]"),
        ):
            with self.subTest(profile=profile, category=category):
                extra = self.yaml(
                    "extra.yaml",
                    self.mapping(profile=profile, category=category),
                )
                with self.assertRaises((ValueError, map_gen.yaml.YAMLError)):
                    map_gen.load_dump_types([extra])

    def test_malformed_shapes_are_rejected(self):
        for content in (
            "x.y: [example, BMC_DUMP]",
            "- x.y: [example]",
            "- scalar",
            "- x.y: [example, BMC_DUMP]\n  x.z: [other, BMC_DUMP]",
        ):
            with self.subTest(content=content):
                with self.assertRaises(ValueError):
                    map_gen.load_dump_types([self.yaml("extra.yaml", content)])

    def test_error_duplicates_are_rejected(self):
        errors = self.yaml("errors.yaml", "elog: [x.y]\nother: [x.y]\n")
        with self.assertRaises(ValueError):
            map_gen.load_error_types(errors)

    def test_repeatable_cli_inputs_with_spaces_generate_both_maps(self):
        extra = self.yaml("extra types.yaml", self.mapping())
        for template in ("dump_types.cpp.mako", "dump_types.hpp.mako"):
            output = self.root / template
            subprocess.run(
                [
                    "python3",
                    str(ROOT / "map_gen.py"),
                    "-i",
                    str(ROOT / "example_dump_types.yaml"),
                    "-i",
                    str(extra),
                    "-t",
                    str(ROOT / template),
                    "-o",
                    str(output),
                ],
                check=True,
            )
            self.assertIn("EXAMPLE", output.read_text())
            self.assertIn("USER", output.read_text())

    def test_explicit_relative_paths_use_the_calling_directory(self):
        extra = self.yaml("extra types.yaml", self.mapping())
        errors = self.yaml("errors.yaml", "custom_error: [x.y]\n")
        template = self.root / "custom template.mako"
        template.write_text("${DUMP_TYPE_TABLE[-1]} ${ERROR_TYPE_DICT}")
        build = self.root / "build"
        build.mkdir()
        subprocess.run(
            [
                "python3",
                str(ROOT / "map_gen.py"),
                "-i",
                os.path.relpath(ROOT / "example_dump_types.yaml", build),
                "-i",
                "../" + extra.name,
                "-j",
                "../" + errors.name,
                "-t",
                "../" + template.name,
                "-o",
                "generated.txt",
            ],
            cwd=build,
            check=True,
        )
        rendered = (build / "generated.txt").read_text()
        self.assertIn("DumpType.Example", rendered)
        self.assertIn("custom_error", rendered)

    def test_defaults_are_independent_of_the_calling_directory(self):
        subprocess.run(
            ["python3", str(ROOT / "map_gen.py")],
            cwd=self.root,
            check=True,
        )
        self.assertIn(
            "DumpTypes::USER", (self.root / "output.cpp").read_text()
        )

    @unittest.skipUnless(
        shutil.which("meson") and shutil.which("ninja"),
        "Meson and Ninja are required",
    )
    def test_meson_file_inputs_work_in_tree_and_in_sibling_builds(self):
        project = self.root / "source"
        project.mkdir()
        (project / "types.yaml").write_text(self.mapping())
        (project / "errors.yaml").write_text("custom_error: [x.y]\n")
        (project / "template.mako").write_text(
            "${DUMP_TYPE_TABLE[-1]} ${ERROR_TYPE_DICT}"
        )
        (project / "meson.build").write_text(
            "project('map-path-test')\n"
            "custom_target('map', output: 'generated.txt', "
            "build_by_default: true, command: [find_program('python3'), "
            f"'{ROOT / 'map_gen.py'}', '-i', files('types.yaml'), "
            "'-j', files('errors.yaml'), '-t', files('template.mako'), "
            "'-o', '@OUTPUT@'])\n"
        )
        for build in (project / "build", self.root / "sibling"):
            with self.subTest(build=build):
                subprocess.run(
                    ["meson", "setup", str(build), str(project)],
                    capture_output=True,
                    check=True,
                )
                subprocess.run(
                    ["ninja", "-C", str(build)],
                    capture_output=True,
                    check=True,
                )
                rendered = (build / "generated.txt").read_text()
                self.assertIn("DumpType.Example", rendered)
                self.assertIn("custom_error", rendered)

    def test_explicit_missing_path_does_not_use_a_script_relative_fallback(
        self,
    ):
        result = subprocess.run(
            [
                "python3",
                str(ROOT / "map_gen.py"),
                "-i",
                "example_dump_types.yaml",
            ],
            cwd=self.root,
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("example_dump_types.yaml", result.stderr)


if __name__ == "__main__":
    unittest.main()
