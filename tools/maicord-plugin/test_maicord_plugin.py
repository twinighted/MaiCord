"""Self-test of maicord-plugin: the background effect tool against real files and the repository's samples.

    python -B tools/maicord-plugin/test_maicord_plugin.py

Everything is written to a temporary directory that is removed afterwards; the real %LOCALAPPDATA%\\MaiCord is
never touched (the dev folder comes from MAICORD_EFFECT_DEV). The compile tests need Windows (the effect compilers
are fxc.exe and d3dcompiler_47.dll) and are skipped, loudly, on other systems.
"""

import contextlib
import io
import json
import os
import re
import shutil
import struct
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPOSITORY = HERE.parent.parent
sys.path.insert(0, str(HERE))
sys.dont_write_bytecode = True

import effect_tool as core  # noqa: E402
import maicord_plugin as cli  # noqa: E402
import mcfx_tool  # noqa: E402

needs_windows = unittest.skipUnless(os.name == "nt", "the effect compilers are fxc.exe and d3dcompiler_47.dll")


def run(*arguments):
    """The command line in this process: (exit code, stdout, stderr)."""
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        code = cli.main([str(a) for a in arguments])
    return code, out.getvalue(), err.getvalue()


@needs_windows
class Case(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="maicord-plugin-test-"))
        self.addCleanup(shutil.rmtree, self.root, True)
        self.effect_dev = self.root / "dev-effects"
        old = os.environ.get("MAICORD_EFFECT_DEV")
        os.environ["MAICORD_EFFECT_DEV"] = str(self.effect_dev)

        def restore():
            os.environ.pop("MAICORD_EFFECT_DEV", None) if old is None else os.environ.__setitem__("MAICORD_EFFECT_DEV", old)

        self.addCleanup(restore)


class EffectTests(Case):
    def effect(self, name="soft-rain"):
        directory = self.root / name
        self.assertEqual(run("effect", "new", name, "--dir", directory, "--author", "Ada")[0], 0)
        return directory

    def test_new_writes_a_buildable_effect(self):
        directory = self.effect("Soft Rain")
        self.assertEqual(sorted(p.name for p in directory.iterdir()), [".gitignore", "README.md", "soft-rain.effect", "soft-rain.hlsl"])
        source = (directory / "soft-rain.hlsl").read_text(encoding="utf-8")
        header = mcfx_tool.parse_header(source)
        self.assertEqual(header["effect"], {"name": "Soft Rain", "authors": "Ada", "license": "MPL-2.0", "version": "0.1.0"})
        self.assertEqual([k["id"] for k in header["knobs"]], ["speed", "mix"])
        self.assertEqual(mcfx_tool.parse_sidecar((directory / "soft-rain.effect").read_text()),
                         {"name": "Soft Rain", "uses": "blue_noise", "blend": "normal", "resolution": "50", "fps": "24",
                          "knobs": " ".join(["400", "350"] + ["0"] * 30)})
        self.assertEqual(run("effect", "new", "x", "--dir", directory)[0], 1, "an effect folder is not overwritten")

    def test_build_with_both_compilers(self):
        directory = self.effect()
        for compiler in ("d3dcompiler", "auto"):
            code, out, err = run("effect", "build", "--dir", directory, "--compiler", compiler)
            self.assertEqual(code, 0, out + err)
            self.assertIn("texture reads", out)
            package = (directory / "build" / "soft-rain.mcfx").read_bytes()
            self.assertEqual(package[:4], b"MCFX")
            sections = self.sections(package)
            self.assertEqual(sorted(sections), [1, 2, 5])
            self.assertEqual(sections[2][:4], b"DXBC")
            manifest = json.loads(sections[1])
            self.assertEqual((manifest["slug"], manifest["name"], manifest["interface"], manifest["blend"], manifest["uses"]),
                             ("soft-rain", "Soft Rain", 1, "normal", ["blue_noise"]))
            self.assertEqual(manifest["authors"], [{"name": "Ada"}])
            self.assertEqual([k["id"] for k in manifest["knobs"]], ["speed", "mix"])
            self.assertEqual(sections[5].decode(), (directory / "soft-rain.hlsl").read_text(encoding="utf-8"))
            self.assertEqual(sorted(p.name for p in (directory / "build").iterdir()), ["soft-rain.mcfx"])

    @staticmethod
    def sections(package):
        magic, version, count, total, zero = struct.unpack_from("<4sHHII", package, 0)
        assert (magic, version, total, zero) == (b"MCFX", 1, len(package), 0), "the container header"
        found, last = {}, 16 + 16 * count
        for index in range(count):
            kind, offset, size, pad = struct.unpack_from("<IIII", package, 16 + 16 * index)
            assert pad == 0 and offset == last, "sections are packed back to back"
            found[kind] = package[offset:offset + size]
            last = offset + size
        assert last == len(package), "the last section ends the file"
        return found

    def test_build_keeps_the_sidecar_in_step(self):
        directory = self.effect()
        source = directory / "soft-rain.hlsl"
        text = source.read_text(encoding="utf-8").replace("// @knob mix   float 0..1 = 0.35", "// @knob mix   float 0..1 = 0.6")
        source.write_text(text, encoding="utf-8")
        sidecar = directory / "soft-rain.effect"
        sidecar.write_text(sidecar.read_text().replace("resolution=50", "resolution=75").replace("fps=24", "fps=30"))
        self.assertEqual(run("effect", "build", "--dir", directory)[0], 0)
        values = mcfx_tool.parse_sidecar(sidecar.read_text())
        self.assertEqual((values["resolution"], values["fps"], values["knobs"]), ("75", "30", " ".join(["400", "600"] + ["0"] * 30)))
        manifest = json.loads(self.sections((directory / "build" / "soft-rain.mcfx").read_bytes())[1])
        self.assertEqual((manifest["resolution"], manifest["fps"]), (75, 30))

    def test_the_sidecar_holds_every_knob_value(self):
        """Knobs past the first twelve values (here a colour on row 4) reach the sidecar."""
        directory = self.effect()
        source = directory / "soft-rain.hlsl"
        knobs = "".join(f'// @knob k{i} float 0..20 = {i + 1} "K{i}"\n' for i in range(14))
        defines = "".join(f"#define knob_k{i} (mc_knobs[{(i + 2) // 4}].{'xyzw'[(i + 2) % 4]})\n" for i in range(14))
        text = source.read_text(encoding="utf-8").replace("// @uses", knobs + '// @knob tint color = #FF8000 "Tint"\n// @uses')
        text = text.replace("#define knob_mix   (mc_knobs[0].y)\n", "#define knob_mix   (mc_knobs[0].y)\n" + defines +
                            "#define knob_tint (mc_knobs[4].rgb)\n")
        source.write_text(text, encoding="utf-8")
        code, out, err = run("effect", "build", "--dir", directory, "--compiler", "d3dcompiler")
        self.assertEqual(code, 0, out + err)
        values = [int(v) for v in mcfx_tool.parse_sidecar((directory / "soft-rain.effect").read_text())["knobs"].split()]
        self.assertEqual(len(values), mcfx_tool.KNOB_ROWS * 4)
        self.assertEqual(values[2:16], [(i + 1) * 1000 for i in range(14)])
        self.assertEqual(values[16:20], [1000, 502, 0, 0], "the colour's rgb on row 4, beyond the old twelve values")

    def test_ambient_inputs_make_an_interface_2_package(self):
        directory = self.effect()
        source = directory / "soft-rain.hlsl"
        source.write_text(source.read_text(encoding="utf-8").replace("// @uses blue_noise", "// @uses appearance blue_noise clock")
                          .replace("wave * knob_mix", "wave * knob_mix * (1.0 - 0.5 * mc_ambient.dark) * mc_daylight(6.0, 19.0)"),
                          encoding="utf-8")
        code, out, err = run("effect", "build", "--dir", directory, "--compiler", "d3dcompiler")
        self.assertEqual(code, 0, out + err)
        manifest = json.loads(self.sections((directory / "build" / "soft-rain.mcfx").read_bytes())[1])
        self.assertEqual((manifest["interface"], manifest["uses"]), (2, ["blue_noise", "clock", "appearance"]))
        self.assertEqual(mcfx_tool.parse_sidecar((directory / "soft-rain.effect").read_text())["uses"], "blue_noise clock appearance")
        self.assertEqual(mcfx_tool.interface_of({"uses": ["blue_noise", "pointer"]}), 1, "an effect without them stays interface 1")

    def test_a_pass_graph_makes_an_interface_3_package(self):
        """spark-ribbon: four passes, two targets, six shaders of two stages, in DXBC and SHADERS."""
        directory = self.root / "spark-ribbon"
        shutil.copytree(REPOSITORY / "samples" / "effects" / "spark-ribbon", directory)
        code, out, err = run("effect", "build", "--dir", directory, "--compiler", "d3dcompiler")
        self.assertEqual(code, 0, out + err)
        self.assertIn("in 6 shaders", out)
        sections = self.sections((directory / "build" / "spark-ribbon.mcfx").read_bytes())
        self.assertEqual(sorted(sections), [1, 2, 5, 9])
        manifest = json.loads(sections[1])
        self.assertEqual(manifest["interface"], 3)
        self.assertEqual(manifest["targets"], [{"format": "rgba32f", "size": [32, 32], "persistent": True},
                                               {"format": "rgba16f", "scale": 50}])
        self.assertEqual(manifest["passes"], [{"ps": 0, "target": 0, "inputs": [0]},
                                              {"ps": 2, "vs": 1, "grid": [96, 24], "target": 1, "blend": "add", "clear": True},
                                              {"ps": 3, "inputs": [1]},
                                              {"ps": 5, "vs": 4, "quads": 1024, "inputs": [0], "blend": "add"}])
        # SHADERS: shaders 1..5, whole containers back to back, of the stage each pass uses them as.
        def stage(code):  # the version token of the shader chunk: 0x50 is ps_5_0, 0x10050 vs_5_0
            chunks = struct.unpack_from("<I", code, 28)[0]
            for at in struct.unpack_from(f"<{chunks}I", code, 32):
                if code[at:at + 4] in (b"SHEX", b"SHDR"):
                    return struct.unpack_from("<I", code, at + 8)[0]

        blob, stages = sections[9], []
        while blob:
            size = struct.unpack_from("<I", blob, 24)[0]
            stages.append(stage(blob[:size]))
            blob = blob[size:]
        self.assertEqual((stage(sections[2]), stages), (0x50, [0x10050, 0x50, 0x50, 0x10050, 0x50]))
        sidecar = mcfx_tool.parse_sidecar((directory / "spark-ribbon.effect").read_text())
        self.assertEqual((json.loads(sidecar["targets"]), json.loads(sidecar["passes"])), (manifest["targets"], manifest["passes"]))

    def test_graph_errors(self):
        good = '// @effect name="X" license="MIT"\n// @blend normal\n// @target a rgba16f 50%\n'
        self.assertIsNone(mcfx_tool.graph_of(mcfx_tool.parse_header('// @effect name="X" license="MIT"\n// @blend normal\n')))
        for text, needle in (
                ("// @pass p to=a\n", "draws the output"),
                ("// @pass p to=a in=a\n// @pass q\n", "persistent"),
                ("// @pass p vs=v\n", "grid=WxH or quads=N"),
                ("// @pass p grid=4x4\n", "grid=WxH or quads=N"),
                ("// @pass p vs=v grid=1x4\n", "2x2"),
                ("// @pass p vs=v quads=16385\n", "quads is 1"),
                ("// @pass p in=b\n", "no target 'b'"),
                ("// @pass p in=out\n", "no target 'out'"),
                ("// @pass p blend=multiply\n", "cannot read"),
                ("// @pass p\n" * 7, "at most 6 passes"),
                ("// @target b rgba32f 512x512 persistent\n// @target c rgba8 1x1\n// @pass p\n", "MiB"),
                ("// @target b rgba32f 100% persistent\n// @pass p\n", "per output pixel"),
                ("// @target b rgba8 513x2\n// @pass p\n", "fixed size"),
                ("// @pass p vs=p quads=1\n", "both a vertex and a pixel")):
            with self.assertRaises(core.ToolError, msg=text) as caught:
                mcfx_tool.graph_of(mcfx_tool.parse_header(good + text))
            self.assertIn(needle, str(caught.exception))
        with self.assertRaises(core.ToolError):
            mcfx_tool.parse_header(good)  # a target nothing draws
        with self.assertRaises(core.ToolError):
            mcfx_tool.parse_header(good + "// @target b rgba64 4x4\n// @pass p\n")

    def test_textures_are_packed_and_float_data_is_interface_3(self):
        directory = self.effect()
        source = directory / "soft-rain.hlsl"
        source.write_text(source.read_text(encoding="utf-8").replace("// @uses blue_noise", "// @uses blue_noise texture0 texture2")
                          .replace("wave * knob_mix", "wave * knob_mix * mc_tex0.Load(int3(0, 0, 0)).r * mc_tex2.Load(int3(0, 0, 0)).g"),
                          encoding="utf-8")
        code, out, err = run("effect", "build", "--dir", directory, "--compiler", "d3dcompiler")
        self.assertEqual(code, 1, "a declared texture needs its file")
        self.assertIn("texture0.png", err)
        png = (b"\x89PNG\r\n\x1a\n" + struct.pack(">I4sIIBBBBB", 13, b"IHDR", 2, 2, 8, 6, 0, 0, 0) + bytes(4))
        (directory / "texture0.png").write_bytes(png)
        (directory / "texture2.mcft").write_bytes(struct.pack("<4sHH8f", b"MCFT", 2, 1, 0.5, 2.0, -1.0, 1.0, 0, 0, 0, 1))
        code, out, err = run("effect", "build", "--dir", directory, "--compiler", "d3dcompiler")
        self.assertEqual(code, 0, out + err)
        sections = self.sections((directory / "build" / "soft-rain.mcfx").read_bytes())
        self.assertEqual((sorted(sections), sections[3], sections[7][:8]), ([1, 2, 3, 5, 7], png, b"MCFT\x02\x00\x01\x00"))
        self.assertEqual(json.loads(sections[1])["interface"], 3)
        (directory / "texture2.mcft").write_bytes(b"MCFT" + bytes(8))
        self.assertEqual(run("effect", "build", "--dir", directory, "--compiler", "d3dcompiler")[0], 1, "a bad float texture")

    def test_preview_simulates_the_clock_and_appearance(self):
        directory = self.effect()
        path = self.effect_dev / mcfx_tool.SIMULATION_FILE
        code, out, err = run("effect", "preview", "--dir", directory, "--time", "18:30", "--appearance", "light")
        self.assertEqual(code, 0, out + err)
        self.assertIn("time 18:30", out)
        self.assertIn("does not declare @uses clock appearance", out)
        self.assertEqual(mcfx_tool.parse_sidecar(path.read_text()), {"time": "18:30", "appearance": "light"})
        # A later run changes one key and keeps the others; a running day starts from the simulated time.
        self.assertEqual(run("effect", "preview", "--dir", directory, "--appearance", "dark", "--day-seconds", "120",
                             "--date", "12-24")[0], 0)
        self.assertEqual(mcfx_tool.parse_sidecar(path.read_text()),
                         {"time": "18:30", "date": "12-24", "day_seconds": "120", "appearance": "dark"})
        self.assertIn("simulates", run("effect", "preview", "--dir", directory)[1], "a plain preview says what is simulated")
        for bad in (("--time", "24:00"), ("--date", "02-30"), ("--day-seconds", "5")):
            code, out, err = run("effect", "preview", "--dir", directory, *bad)
            self.assertEqual(code, 1, bad)
        self.assertEqual(run("effect", "preview", "--dir", directory, "--real-inputs")[0], 0)
        self.assertFalse(path.exists())

    def test_a_missing_define_is_reported_with_the_line_to_add(self):
        directory = self.effect()
        source = directory / "soft-rain.hlsl"
        source.write_text(source.read_text(encoding="utf-8").replace("#define knob_mix   (mc_knobs[0].y)\n", ""), encoding="utf-8")
        code, out, err = run("effect", "build", "--dir", directory)
        self.assertEqual(code, 1)
        self.assertIn("#define knob_mix (mc_knobs[0].y)", err)

    def test_compile_errors_say_where(self):
        directory = self.effect()
        source = directory / "soft-rain.hlsl"
        source.write_text(source.read_text(encoding="utf-8").replace("return float4(colour", "return float4(undeclared"), encoding="utf-8")
        for compiler in ("d3dcompiler", "fxc"):
            if compiler == "fxc" and not mcfx_tool.find_fxc():
                continue
            code, out, err = run("effect", "build", "--dir", directory, "--compiler", compiler)
            self.assertEqual(code, 1)
            self.assertIn("undeclared", err)
            self.assertRegex(err, r"soft-rain\.hlsl\(\d+,\d+(-\d+)?\)|\(\d+,\d+(-\d+)?\)")
        self.assertFalse((directory / "build" / "soft-rain.mcfx").exists())

    def test_preview_copies_into_the_dev_folder(self):
        directory = self.effect()
        code, out, err = run("effect", "preview", "--dir", directory)
        self.assertEqual(code, 0, out + err)
        self.assertIn("copied", out)
        self.assertEqual((self.effect_dev / "soft-rain.mcfx").read_bytes(), (directory / "build" / "soft-rain.mcfx").read_bytes())
        self.assertIn("unchanged", run("effect", "preview", "--dir", directory)[1])
        source = directory / "soft-rain.hlsl"
        source.write_text(source.read_text(encoding="utf-8").replace("0.5 + 0.5 * sin", "0.4 + 0.6 * sin"), encoding="utf-8")
        self.assertIn("copied", run("effect", "preview", "--dir", directory)[1])
        self.assertEqual(sorted(p.name for p in self.effect_dev.iterdir()), ["soft-rain.mcfx"])

    def test_the_repositorys_samples_build(self):
        """Every sample compiles and its sidecar says what the comments say."""
        for sample in sorted((REPOSITORY / "samples" / "effects").iterdir()):
            if not sample.is_dir():
                continue
            directory = self.root / sample.name
            shutil.copytree(sample, directory)
            before = (directory / f"{sample.name}.effect").read_text()
            code, out, err = run("effect", "build", "--dir", directory, "--compiler", "d3dcompiler")
            self.assertEqual(code, 0, f"{sample.name}: {out}{err}")
            after = mcfx_tool.parse_sidecar((directory / f"{sample.name}.effect").read_text())
            expected = mcfx_tool.parse_sidecar(before)
            knobs = lambda text: [int(v) for v in text.split()]
            self.assertTrue(all(abs(a - b) <= 1 for a, b in zip(knobs(after.pop("knobs")), knobs(expected.pop("knobs")))),
                            f"{sample.name}: the knob defaults match (to the sidecar's rounding)")
            self.assertEqual(after, expected, f"{sample.name}: the generated sidecar matches the committed one")

    def test_header_errors(self):
        good = '// @effect name="X" license="MIT"\n// @blend normal\n'
        mcfx_tool.parse_header(good)
        for text, needle in (
                ('// @effect name="X" license="MIT"\n', "@blend"),
                ('// @blend normal\n', "@effect needs"),
                (good + "// @uses sparkles\n", "@uses"),
                (good + "// @knob a float 5..1 = 2 \"A\"\n", "min < max"),
                (good + "// @knob a int 0..2.5 = 1 \"A\"\n", "integers"),
                (good + "// @knob a toggle = maybe \"A\"\n", "on or = off"),
                (good + "// @knob a color = red \"A\"\n", "#RRGGBB"),
                (good + '// @knob a choice "x" = 0 "A"\n', "2 to 16"),
                (good + "// @knob a float 0..1 = 0.5\n", "label"),
                (good + '// @knob a float 0..1 = 0.5 "A"\n// @knob a float 0..1 = 0.5 "B"\n', "same id")):
            with self.assertRaises(core.ToolError, msg=text) as caught:
                mcfx_tool.parse_header(text)
            self.assertIn(needle, str(caught.exception))

    def test_percent_knobs(self):
        good = '// @effect name="X" license="MIT"\n// @blend normal\n'
        header = mcfx_tool.parse_header(good + '// @knob reach float 0.3..1 = 0.75 % "Reach"\n// @knob plain float 0..1 = 0.5 "Plain"\n')
        self.assertEqual(header["knobs"][0], {"id": "reach", "type": "float", "label": "Reach", "min": 0.3, "max": 1,
                                              "default": 0.75, "percent": True})
        self.assertNotIn("percent", header["knobs"][1])
        for text in ('// @knob a int 0..4 = 2 % "A"\n', '// @knob a toggle = on % "A"\n', '// @knob a color = #FFFFFF % "A"\n'):
            with self.assertRaises(core.ToolError, msg=text):
                mcfx_tool.parse_header(good + text)

    def test_knob_slots(self):
        knobs = [{"id": "a", "type": "float"}, {"id": "b", "type": "toggle"}, {"id": "c", "type": "color", "default": "#FF8000"},
                 {"id": "d", "type": "int", "default": 3}, {"id": "e", "type": "choice", "default": 1}]
        self.assertEqual(mcfx_tool.assign_slots(knobs), [(0, 0), (0, 1), (1, None), (2, 0), (2, 1)])
        self.assertEqual(mcfx_tool.define_text(knobs[2], (1, None)), "#define knob_c (mc_knobs[1].rgb)")
        self.assertEqual(mcfx_tool.define_text(knobs[1], (0, 1)), "#define knob_b (mc_knobs[0].y != 0)")
        self.assertEqual(mcfx_tool.define_text(knobs[3], (2, 0)), "#define knob_d ((int)mc_knobs[2].x)")
        too_many = [{"id": f"k{i}", "type": "color"} for i in range(9)]
        with self.assertRaises(core.ToolError):
            mcfx_tool.assign_slots(too_many)

    def test_lint(self):
        counts = mcfx_tool.lint("ps_5_0\n dcl_constantbuffer CB0[1], immediateIndexed\n dcl_sampler s1, mode_default\n"
                                " dcl_resource_texture2d (float,float,float,float) t3\n sample_l r0.xyzw, v0, t3.xyzw, s1, l(0)\n"
                                " mul r0.x, r0.x, r0.y\n ret\n")
        self.assertEqual(counts, {"instructions": 2, "samples": 1})
        for text, needle in (("dcl_constantbuffer CB1[4], immediateIndexed\n", "b0"),
                             ("dcl_sampler s3, mode_default\n", "s0-s2"),
                             ("dcl_resource_texture2d (float,float,float,float) t5\n", "t0-t4"),
                             ("dcl_uav_typed_texture2d (float,float,float,float) u0\n", "uav"),
                             ("dcl_resource_texture3d (float,float,float,float) t0\n", "3D"),
                             ("mov r0.x, r0.y\n" * (mcfx_tool.INSTRUCTIONS_MAX + 1), "instructions"),
                             ("sample r0.x, v0, t0.x, s0\n" * (mcfx_tool.SAMPLES_MAX + 1), "texture reads")):
            with self.assertRaises(core.ToolError, msg=text[:30]) as caught:
                mcfx_tool.lint(text)
            self.assertIn(needle, str(caught.exception))
        graph = "vs_5_0\n dcl_resource_texture2d (float,float,float,float) t10\n ld r0.xyzw, v0, t10.xyzw\n ret\n"
        self.assertEqual(mcfx_tool.lint(graph, 10), {"instructions": 1, "samples": 1}, "interface 3 binds t0-t10")
        with self.assertRaises(core.ToolError):
            mcfx_tool.lint(graph.replace("t10", "t11"), 10)
        self.assertIn("light", mcfx_tool.cost_hint({"instructions": 20, "samples": 1}))
        self.assertIn("heavy", mcfx_tool.cost_hint({"instructions": 3000, "samples": 1}))

    def test_container_limits(self):
        with self.assertRaises(core.ToolError):
            mcfx_tool.pack_mcfx({"MANIFEST": b"{}", "DXBC": b"x" * mcfx_tool.PACKAGE_MAX})
        package = mcfx_tool.pack_mcfx({"SOURCE": b"s", "DXBC": b"DXBC", "MANIFEST": b"{}"})
        self.assertEqual(sorted(self.sections(package)), [1, 2, 5])


class ParsingTests(unittest.TestCase):
    """The parts of the tool that need no shader compiler run everywhere."""

    sections = staticmethod(EffectTests.sections)


# The parsing, lint and container checks of EffectTests, over a plain TestCase, so they run without Windows.
def _pure(name):
    return getattr(EffectTests, name)


ParsingTests.test_graph_errors = _pure("test_graph_errors")
ParsingTests.test_header_errors = _pure("test_header_errors")
ParsingTests.test_percent_knobs = _pure("test_percent_knobs")
ParsingTests.test_knob_slots = _pure("test_knob_slots")
ParsingTests.test_lint = _pure("test_lint")
ParsingTests.test_container_limits = _pure("test_container_limits")


if __name__ == "__main__":
    unittest.main()
