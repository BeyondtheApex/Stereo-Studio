"""Compile the solver source, its independent renderer consumers and the ECS schema."""
from pathlib import Path
import subprocess
import sys


here = Path(__file__).resolve().parent
node, exe, output = sys.argv[1:]
folder = Path(output).resolve()
folder.mkdir(parents=True, exist_ok=True)
for stem, args in (
    ("SolverWorld", ["--runtime", here / "SolverWorld.ts"]),
    ("Surfaces", ["--renderer", here / "Surfaces.ts", "--shaders", here / "solver-surfaces.json"]),
    ("Solver", ["--renderer", here / "Solver.ts", "--shaders", here / "solver-programs.json"]),
):
    subprocess.run([node, here.parents[1] / "authoring/build.mjs", *args, "--out", folder / (stem + ".ir.json")],
                   cwd=folder, check=True, timeout=80)
subprocess.run([exe, folder], cwd=folder, check=True, timeout=80)
