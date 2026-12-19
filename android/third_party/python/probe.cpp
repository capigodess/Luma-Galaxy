#include <Python.h>
extern "C" int probe() { return (int)PY_VERSION_HEX; }
