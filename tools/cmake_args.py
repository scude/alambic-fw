# tools/cmake_args.py
from SCons.Script import Import 
Import("env")

name = env["PIOENV"]
env.Append(CMAKE_EXTRA_ARGS=[f"-DPIOENV_NAME={name}"])
print(f"[cmake_args] PIOENV_NAME={name}")
