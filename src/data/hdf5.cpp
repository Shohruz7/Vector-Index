// HDF5 reader (ann-benchmarks files). Behind the CMake option VINDEX_HDF5, off by default.
//
// M1 ships only the switch: GloVe-100 is read by the Python harness (h5py). The C++ reader is
// tracked under "Later" in docs/PROGRESS.md; until then this throws a clear error.
#include <string>

#include "vindex/data.hpp"
#include "vindex/error.hpp"

namespace vindex {

bool hdf5_supported() noexcept { return false; }

Matrix<float> load_hdf5_f32(const std::filesystem::path& path, std::string_view dataset) {
  throw Error("cannot read '" + std::string(dataset) + "' from " + path.string() +
              ": vindex was built without HDF5 support (C++ HDF5 reader not implemented yet; "
              "use the Python harness for HDF5 datasets)");
}

}  // namespace vindex
