#include <pybind11/pybind11.h>

namespace py = pybind11;

PYBIND11_MODULE(_pk, m) {
  m.doc() = "C++ poker engine bindings";
  m.def("version", [] { return "0.1.0"; });
}
