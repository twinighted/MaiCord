#!/usr/bin/env python3
"""maicord-plugin: write, build and preview MaiCord background effects.

    maicord-plugin effect new <name>       an effect project: <slug>.hlsl, <slug>.effect, README.md, .gitignore
    maicord-plugin effect build            compile, lint and pack build/<slug>.mcfx
    maicord-plugin effect preview          build, then copy the .mcfx into Developer Mode's dev folder

Python 3.9 or newer, standard library only. samples/effects/README.md is the guide.
"""

from __future__ import annotations

import argparse
import sys

from effect_tool import ToolError


def effect_command(name: str):
    """Runs mcfx_tool.<name>; mcfx_tool is imported only when an effect command runs."""
    def run(arguments) -> int:
        import mcfx_tool
        return getattr(mcfx_tool, name)(arguments)
    return run


def parser() -> argparse.ArgumentParser:
    top = argparse.ArgumentParser(prog="maicord-plugin", description=__doc__.split("\n\n")[0])
    commands = top.add_subparsers(dest="command", required=True)

    def common(p):
        p.add_argument("--include", help="a folder with include/maicord/render/effects/background.hlsli "
                                         "(default: this repository)")
        p.add_argument("--dir", help="the effect folder (default: the current folder)")

    effect = commands.add_parser("effect", help="background effects: new, build, preview")
    effects = effect.add_subparsers(dest="effect_command", required=True)

    def shader_compiler(p):
        p.add_argument("--compiler", choices=("auto", "fxc", "d3dcompiler"), default="auto",
                       help="auto: fxc.exe when the Windows SDK has it, else the in-box d3dcompiler_47.dll "
                            "(Windows only; on Linux use --dxbc-from)")
        p.add_argument("--glsl", choices=("auto", "yes", "no"), default="auto",
                       help="the GLSL section of interface 4 (Linux clients): auto adds it when the pinned toolchain "
                            "is there (MAICORD_GLSL_TOOLCHAIN, or Linux in a MaiCord checkout), yes requires it, "
                            "no builds interface 3 or below")
        p.add_argument("--dxbc-from", metavar="MCFX",
                       help="take the DXBC sections of this package of the same HLSL instead of compiling (a Linux "
                            "runner adds the GLSL section to what a Windows one built)")

    p = effects.add_parser("new", help="create an effect project")
    p.add_argument("name", help="the effect's name, e.g. aurora or \"Soft Rain\"")
    p.add_argument("--dir", help="where to create it (default: ./<slug>)")
    p.add_argument("--author", help="the author named in @effect")
    p.set_defaults(run=effect_command("command_effect_new"))

    p = effects.add_parser("build", help="compile, lint and pack build/<slug>.mcfx")
    common(p)
    shader_compiler(p)
    p.set_defaults(run=effect_command("command_effect_build"))

    p = effects.add_parser("preview", help="build and copy the .mcfx into the Developer Mode folder")
    common(p)
    shader_compiler(p)
    p.add_argument("--dev-folder", help="default: MAICORD_EFFECT_DEV or %%LOCALAPPDATA%%\\MaiCord\\effects\\dev "
                                        "($XDG_DATA_HOME/maicord/effects/dev on Linux)")
    p.add_argument("--watch", action="store_true", help="rebuild and copy whenever the HLSL changes")
    simulated = p.add_argument_group("simulated inputs", "what every effect reads for @uses clock and appearance, "
                                     "kept in the dev folder until --real-inputs; a change glides as a real one does")
    simulated.add_argument("--time", metavar="HH:MM", help="the local time of day")
    simulated.add_argument("--date", metavar="MM-DD", help="the local date (month and day)")
    simulated.add_argument("--day-seconds", type=int, metavar="N", help="a whole day passes in N seconds, from --time")
    simulated.add_argument("--appearance", choices=("dark", "light"), help="the light or dark appearance")
    simulated.add_argument("--real-inputs", action="store_true", help="back to the real clock and appearance")
    p.set_defaults(run=effect_command("command_effect_preview"))
    return top


def main(argv=None) -> int:
    arguments = parser().parse_args(argv)
    try:
        return arguments.run(arguments)
    except ToolError as error:
        print(f"maicord-plugin: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
