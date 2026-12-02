# Build the sketch folder that has the same name as the PlatformIO environment,
# e.g. env:final builds final/final.ino and env:03_raw_gyro builds 03_raw_gyro/.
import os

Import("env")

sketch_dir = os.path.join(env.subst("$PROJECT_DIR"), env.subst("$PIOENV"))
if not os.path.isdir(sketch_dir):
    raise SystemExit(f"No sketch folder for environment '{env.subst('$PIOENV')}': {sketch_dir}")
env.Replace(PROJECT_SRC_DIR=sketch_dir)
