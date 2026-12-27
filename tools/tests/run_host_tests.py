"""Compiles esphome/components/syncbox/syncbox.cpp for this computer and tests it with a simulated strip and network.
    pip install ziglang && python tools/tests/run_host_tests.py [folder with syncbox.cpp]      (or set CXX to a C++20 compiler)"""
import os
import subprocess
import sys
import tempfile

here = os.path.dirname(os.path.abspath(__file__))
src = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(here, "..", "..", "esphome", "components", "syncbox")
HEADERS = """Arduino.h rtos_pub.h arm_arch.h spi_pub.h esphome/core/color.h esphome/core/component.h esphome/core/hal.h
esphome/core/helpers.h esphome/core/macros.h esphome/core/version.h esphome/core/application.h esphome/core/log.h
esphome/components/light/addressable_light.h esphome/components/light/addressable_light_effect.h
esphome/components/light/esp_color_view.h esphome/components/network/util.h esphome/components/socket/socket.h""".split()

with tempfile.TemporaryDirectory() as tmp:
    for h in HEADERS:
        path = os.path.join(tmp, h)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write('#pragma once\n#include "stub.h"\n')
    exe = os.path.join(tmp, "test.exe")
    cxx = [os.environ["CXX"]] if "CXX" in os.environ else [sys.executable, "-m", "ziglang", "c++"]
    cmd = cxx + ["-std=c++20", "-O1", "-g", "-fsanitize=undefined", "-fno-sanitize-recover=undefined", "-Wall", "-Wno-unused",
                 "-DUSE_BK72XX", "-DSYNCBOX_VIDEO", "-DSYNCBOX_SATELLITES", "-DSYNCBOX_UDP_RAW", "-I", tmp, "-I", here, "-I", src,
                 os.path.join(here, "test_syncbox.cpp"), "-o", exe]
    subprocess.run(cmd, check=True)
    sys.exit(subprocess.run([exe]).returncode)
