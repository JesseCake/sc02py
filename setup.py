"""Builds the C library (csrc/) into the extension module sc02py._sc02 at install time.  Metadata is in pyproject.toml."""
import os
import sys
from setuptools import Extension, setup

try:
    from wheel.bdist_wheel import bdist_wheel

    class bdist_wheel_abi3(bdist_wheel):
        """The module only uses the stable ABI, so one wheel per platform serves every Python 3.9+."""
        def get_tag(self):
            python, abi, plat = super().get_tag()
            return ("cp39", "abi3", plat) if python.startswith("cp") else (python, abi, plat)
    cmdclass = {"bdist_wheel": bdist_wheel_abi3}
except ImportError:
    cmdclass = {}

C_SOURCES = ["sc02.c", "sc02_seq.c", "sc02_text.c", "sc02_pyext.c"]
# Windows exports nothing from a DLL by default: name what ctypes calls.
EXPORTS = """sc02_init sc02_write sc02_read_reg sc02_request sc02_set_xck sc02_set_snap_pitch sc02_ticks sc02_render_f32
sc02_render_i16 sc02_render_until_request_f32 sc02_render_until_request_i16 sc02_phoneme_name sc02_phoneme_code
sc02_power_on sc02_pitch_regs sc02_seq_init sc02_seq_push_row sc02_seq_push sc02_seq_say_ex sc02_seq_pending
sc02_seq_space sc02_seq_idle sc02_seq_render_f32 sc02_seq_render_i16 sc02_text_cfg_init sc02_text_to_phonemes""".split()

ext = Extension(
    "sc02py._sc02",
    sources=[os.path.join("csrc", s) for s in C_SOURCES],
    include_dirs=["csrc"],
    depends=[os.path.join("csrc", h) for h in os.listdir("csrc") if h.endswith(".h")],
    libraries=[] if sys.platform == "win32" else ["m"],
    extra_compile_args=["/O2"] if sys.platform == "win32" else ["-O2"],
    export_symbols=EXPORTS + ["PyInit__sc02", "sc02_py_sizeof_chip", "sc02_py_sizeof_seq"] if sys.platform == "win32" else None,
    py_limited_api=True,
)

setup(ext_modules=[ext], cmdclass=cmdclass)
