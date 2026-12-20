/* sc02_pyext -- makes the C library a Python extension module (sc02py._sc02) so pip builds it at install time.
   The module itself is empty: sc02py loads this same file with ctypes and calls the library's functions directly.
   Also two size helpers, so Python can allocate the caller-owned state blocks without mirroring the structs.
   Not part of the C library; it lives only in the Python package. */
#define Py_LIMITED_API 0x03090000
#include <Python.h>

#include "sc02.h"
#include "sc02_seq.h"

#if defined(_WIN32)
#define SC02_PY_EXPORT __declspec(dllexport)
#else
#define SC02_PY_EXPORT __attribute__((visibility("default")))
#endif

SC02_PY_EXPORT size_t sc02_py_sizeof_chip(void) { return sizeof(sc02_t); }
SC02_PY_EXPORT size_t sc02_py_sizeof_seq(void) { return sizeof(sc02_seq_t); }

static struct PyModuleDef sc02_module = { PyModuleDef_HEAD_INIT, "_sc02", "the sc02 C library (used through ctypes)", -1, NULL };

PyMODINIT_FUNC PyInit__sc02(void) { return PyModule_Create(&sc02_module); }
