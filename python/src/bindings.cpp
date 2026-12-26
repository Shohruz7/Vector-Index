// Python bindings for vindex::Index (ADR 0013).
#include <nanobind/nanobind.h>
#include <nanobind/ndarray.h>
#include <nanobind/stl/filesystem.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/pair.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/string_view.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "parallel_for.hpp"
#include "vindex/error.hpp"
#include "vindex/filter.hpp"
#include "vindex/index.hpp"
#include "vindex/metric.hpp"

namespace nb = nanobind;

namespace {

using vindex::Index;
using vindex::InvalidArgument;

// No dtype: nanobind would copy the array to make it fit.
using AnyArray = nb::ndarray<nb::ro>;

template <class T>
struct ArrayView {
  std::span<const T> data;  // rows * cols elements, row-major
  std::size_t rows = 0;
  std::size_t cols = 0;  // 1 for a 1-D array
};

std::string describe(nb::dlpack::dtype dtype) {
  std::string_view kind;
  switch (static_cast<nb::dlpack::dtype_code>(dtype.code)) {
    case nb::dlpack::dtype_code::Int:
      kind = "int";
      break;
    case nb::dlpack::dtype_code::UInt:
      kind = "uint";
      break;
    case nb::dlpack::dtype_code::Float:
      kind = "float";
      break;
    case nb::dlpack::dtype_code::Complex:
      kind = "complex";
      break;
    case nb::dlpack::dtype_code::Bool:
      kind = "bool";
      break;
    default:
      return std::format("type code {}, {} bits", dtype.code, dtype.bits);
  }
  return std::format("{}{}", kind, dtype.bits);
}

// Takes the object as it is: a typed argument would reject a list or a big-endian array with
// nanobind's "incompatible function arguments", which doesn't say how to fix it.
AnyArray as_array(nb::handle object, std::string_view name, std::string_view fix) {
  AnyArray out;
  if (object.is_none() || !nb::try_cast(object, out, false)) {
    throw nb::type_error(
        std::format("{}: expected a NumPy array in native byte order; convert with {}", name, fix)
            .c_str());
  }
  return out;
}

// The one place a NumPy pointer becomes a span. Throws TypeError unless the array is a CPU array of
// T with `ndim` dimensions, C-contiguous and aligned for T.
template <class T>
ArrayView<T> view(const AnyArray& a, std::size_t ndim, std::string_view name) {
  const auto fail = [&](std::string_view problem) {
    throw nb::type_error(std::format("{}: {}", name, problem).c_str());
  };
  if (a.dtype() != nb::dtype<T>()) {
    fail(std::format("expected dtype {0}, got {1}; convert with np.ascontiguousarray(x, np.{0})",
                     describe(nb::dtype<T>()), describe(a.dtype())));
  }
  if (a.device_type() != nb::device::cpu::value) {
    fail("expected an array in CPU memory");
  }
  if (a.ndim() != ndim) {
    fail(std::format("expected a {}-D array, got {}-D{}", ndim, a.ndim(),
                     ndim == 2 && a.ndim() == 1 ? "; for one vector pass x[np.newaxis, :]" : ""));
  }
  // The stride of an axis of length 1 is never used, and an empty array has no elements to misread.
  if (a.size() != 0) {
    std::int64_t expected = 1;
    for (std::size_t axis = ndim; axis-- > 0;) {
      if (a.shape(axis) != 1 && a.stride(axis) != expected) {
        fail("expected a C-contiguous array; convert with np.ascontiguousarray(x)");
      }
      expected *= static_cast<std::int64_t>(a.shape(axis));
    }
    if (std::bit_cast<std::uintptr_t>(a.data()) % alignof(T) != 0) {
      fail("array data is not aligned for its dtype; copy it with np.array(x)");
    }
  }
  // SAFETY: the checks above make the buffer a.size() consecutive, aligned values of T. `a` holds a
  // reference to the array, so the memory lives as long as the caller keeps `a`.
  return {.data = {static_cast<const T*>(a.data()), a.size()},
          .rows = a.shape(0),
          .cols = ndim == 2 ? a.shape(1) : 1};
}

ArrayView<float> matrix_view(const AnyArray& a, const Index& index, std::string_view name) {
  const ArrayView<float> out = view<float>(a, 2, name);
  if (out.cols != index.dims()) {
    throw InvalidArgument(
        std::format("{}: rows have {} dims, index has {}", name, out.cols, index.dims()));
  }
  return out;
}

void check_threads(std::size_t threads) {
  if (threads == 0) {
    throw InvalidArgument("threads must be >= 1");
  }
}

std::vector<std::uint64_t> read_ids(const AnyArray& ids) {
  std::vector<std::uint64_t> out;
  if (ids.dtype() == nb::dtype<std::int64_t>()) {
    const ArrayView<std::int64_t> in = view<std::int64_t>(ids, 1, "ids");
    out.reserve(in.rows);
    for (const std::int64_t id : in.data) {
      if (id < 0) {
        throw InvalidArgument(std::format("ids: {} is negative (row {})", id, out.size()));
      }
      out.push_back(static_cast<std::uint64_t>(id));
    }
  } else if (ids.dtype() == nb::dtype<std::uint64_t>()) {
    const ArrayView<std::uint64_t> in = view<std::uint64_t>(ids, 1, "ids");
    out.assign(in.data.begin(), in.data.end());
  } else {
    // No advice for float ids: converting them would silently round.
    const auto code = static_cast<nb::dlpack::dtype_code>(ids.dtype().code);
    const bool integer =
        code == nb::dlpack::dtype_code::Int || code == nb::dlpack::dtype_code::UInt;
    throw nb::type_error(std::format("ids: expected dtype int64 or uint64, got {}{}",
                                     describe(ids.dtype()),
                                     integer ? "; convert with np.asarray(ids, np.int64)" : "")
                             .c_str());
  }
  return out;
}

std::string type_of(nb::handle object) {
  return nb::cast<std::string>(object.type().attr("__name__"));
}

std::string read_string(nb::handle object) {
  Py_ssize_t size = 0;
  const char* text = PyUnicode_AsUTF8AndSize(object.ptr(), &size);
  if (text == nullptr) {  // a lone surrogate
    nb::raise_python_error();
  }
  return {text, static_cast<std::size_t>(size)};
}

// `where` names the value in errors, e.g. "tags[3]['lang']".
vindex::TagValue read_tag_value(nb::handle object, const std::string& where) {
  if (PyUnicode_Check(object.ptr()) != 0) {
    return read_string(object);
  }
  // Also NumPy integers. Not bool, which is an int in Python: True would silently equal 1.
  if (PyBool_Check(object.ptr()) != 0 || PyIndex_Check(object.ptr()) == 0) {
    throw nb::type_error(std::format("{}: expected a str, a non-negative int or a list of them, "
                                     "got {}",
                                     where, type_of(object))
                             .c_str());
  }
  const nb::object number = nb::steal(PyNumber_Index(object.ptr()));
  if (!number.is_valid()) {
    nb::raise_python_error();
  }
  std::uint64_t value = 0;
  if (!nb::try_cast(number, value)) {
    throw InvalidArgument(std::format("{}: integers must be from 0 to 2**64 - 1", where));
  }
  return value;
}

// {key: value or list of values}. For a vector's tags, each value is a tag of its own.
vindex::Filter read_dict(nb::handle object, const std::string& name) {
  if (PyDict_Check(object.ptr()) == 0) {
    throw nb::type_error(std::format("{}: expected a dict, got {}", name, type_of(object)).c_str());
  }
  vindex::Filter out;
  for (const nb::handle item : nb::borrow<nb::dict>(object).items()) {
    const nb::handle key = PyTuple_GetItem(item.ptr(), 0);
    const nb::object value = nb::borrow(PyTuple_GetItem(item.ptr(), 1));
    if (PyUnicode_Check(key.ptr()) == 0) {
      throw nb::type_error(std::format("{}: keys must be str, got {}", name, type_of(key)).c_str());
    }
    vindex::Condition condition{.key = read_string(key), .any_of = {}};
    const std::string where = std::format("{}['{}']", name, condition.key);
    if (PyList_Check(value.ptr()) != 0 || PyTuple_Check(value.ptr()) != 0) {
      for (const nb::handle one : value) {
        condition.any_of.push_back(read_tag_value(one, where));
      }
    } else {
      condition.any_of.push_back(read_tag_value(value, where));
    }
    out.push_back(std::move(condition));
  }
  return out;
}

std::vector<std::vector<vindex::Tag>> read_tags(const nb::object& object, std::size_t rows) {
  if (PyList_Check(object.ptr()) == 0 && PyTuple_Check(object.ptr()) == 0) {
    throw nb::type_error(
        std::format("tags: expected a list with one dict per vector, got {}", type_of(object))
            .c_str());
  }
  if (nb::len(object) != rows) {
    throw InvalidArgument(std::format("tags: {} dicts for {} vectors", nb::len(object), rows));
  }
  std::vector<std::vector<vindex::Tag>> out;
  out.reserve(rows);
  for (const nb::handle row : object) {
    std::vector<vindex::Tag> tags;
    for (vindex::Condition& c : read_dict(row, std::format("tags[{}]", out.size()))) {
      for (vindex::TagValue& value : c.any_of) {
        tags.push_back({.key = c.key, .value = std::move(value)});
      }
    }
    out.push_back(std::move(tags));
  }
  if (out.size() != rows) {  // an int-like value's __index__ can run any code
    throw InvalidArgument("tags: changed while they were read");
  }
  return out;
}

// Calls work(i) for every row without the GIL, naming the row in an InvalidArgument. `work` must
// not touch Python objects.
template <class Work>
void for_each_row(std::size_t rows, std::size_t threads, const Work& work) {
  const auto named = [&](std::size_t i) {
    try {
      work(i);
    } catch (const InvalidArgument& e) {
      throw InvalidArgument(std::format("row {}: {}", i, e.what()));
    }
  };
  const nb::gil_scoped_release release;
  vindex::python::parallel_for(rows, threads, named);
}

constexpr std::string_view vectors_fix = "np.ascontiguousarray(x, np.float32)";
constexpr std::string_view ids_fix = "np.asarray(ids, np.int64)";

void add(Index& index, const nb::object& vectors_object, const nb::object& ids_object,
         std::size_t threads, const nb::object& tags_object) {
  check_threads(threads);
  // Kept until the call returns: they hold the references that keep the memory alive.
  const AnyArray vectors = as_array(vectors_object, "vectors", vectors_fix);
  std::optional<AnyArray> ids;
  if (!ids_object.is_none()) {
    ids = as_array(ids_object, "ids", ids_fix);
  }
  const ArrayView<float> in = matrix_view(vectors, index, "vectors");
  const std::vector<std::vector<vindex::Tag>> tags =
      tags_object.is_none() ? std::vector<std::vector<vindex::Tag>>(in.rows)
                            : read_tags(tags_object, in.rows);
  // Slots in use, removed vectors included. removed() is read first: if another thread removes
  // vectors in between, this is too low, and add() itself reports a full index. The other way
  // round it would be too high, and refuse vectors that fit.
  const std::size_t removed = index.removed();
  const std::size_t used = removed + index.size();
  std::vector<std::uint64_t> labels;
  if (ids) {
    labels = read_ids(*ids);
    if (labels.size() != in.rows) {
      throw InvalidArgument(std::format("ids: {} ids for {} vectors", labels.size(), in.rows));
    }
  } else {
    labels.resize(in.rows);
    std::iota(labels.begin(), labels.end(), std::uint64_t{used});
  }
  if (in.rows > index.capacity() - used) {
    throw InvalidArgument(
        std::format("add: {} vectors do not fit ({} of {} used)", in.rows, used, index.capacity()));
  }
  for_each_row(in.rows, threads, [&](std::size_t i) {
    index.add(in.data.subspan(i * in.cols, in.cols), labels[i], tags[i]);
  });
}

std::size_t remove_ids(Index& index, const nb::object& ids_object) {
  const std::vector<std::uint64_t> ids = read_ids(as_array(ids_object, "ids", ids_fix));
  const nb::gil_scoped_release release;
  std::size_t removed = 0;
  for (const std::uint64_t id : ids) {
    removed += index.remove(id) ? 1U : 0U;
  }
  return removed;
}

Index compacted(const Index& index, std::size_t threads) {
  const nb::gil_scoped_release release;
  return index.compacted(threads);
}

template <class T>
using ResultArray = nb::ndarray<nb::numpy, T, nb::ndim<2>>;

// A rows x cols NumPy array over `values`, which a capsule owns from here on.
template <class T>
ResultArray<T> to_numpy(std::unique_ptr<std::vector<T>> values, std::size_t rows,
                        std::size_t cols) {
  // SAFETY: ownership moves to the capsule. unique_ptr keeps the vector if the capsule's
  // constructor throws; after release() the deleter is its only owner, and the vector is never
  // resized, so data() stays valid for the array's life.
  const nb::capsule owner(values.get(), [](void* p) noexcept {
    const std::unique_ptr<std::vector<T>> reclaimed(static_cast<std::vector<T>*>(p));
  });
  std::vector<T>* const owned = values.release();
  return ResultArray<T>(owned->data(), {rows, cols}, owner);
}

std::pair<ResultArray<std::uint64_t>, ResultArray<float>> search(const Index& index,
                                                                 const nb::object& queries_object,
                                                                 std::size_t k, std::size_t ef,
                                                                 std::size_t threads,
                                                                 const nb::object& filter_object) {
  if (k == 0) {
    throw InvalidArgument("search: k must be >= 1");
  }
  check_threads(threads);
  const AnyArray queries = as_array(queries_object, "queries", vectors_fix);
  const ArrayView<float> in = matrix_view(queries, index, "queries");
  std::optional<vindex::Filter> filter;
  if (!filter_object.is_none()) {
    filter = read_dict(filter_object, "filter");
  }
  // The larger of the two result arrays must stay within what an allocation can be, also for an
  // empty batch, whose k NumPy still has to accept.
  constexpr auto max_cells =
      static_cast<std::size_t>(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(std::uint64_t);
  if (k > max_cells / std::max<std::size_t>(in.rows, 1)) {
    throw InvalidArgument(std::format("search: {} queries x k = {} overflows", in.rows, k));
  }
  // Filled with the padding, which rows with fewer than k results keep.
  auto ids = std::make_unique<std::vector<std::uint64_t>>(in.rows * k, vindex::no_label);
  auto distances =
      std::make_unique<std::vector<float>>(in.rows * k, std::numeric_limits<float>::infinity());
  const std::span<std::uint64_t> id_out(*ids);
  const std::span<float> distance_out(*distances);
  for_each_row(in.rows, threads, [&](std::size_t i) {
    const auto query = in.data.subspan(i * in.cols, in.cols);
    const auto found =
        filter ? index.search_filtered(query, k, ef, *filter) : index.search(query, k, ef);
    for (std::size_t c = 0; c < found.size(); ++c) {
      id_out[(i * k) + c] = found[c].label;
      distance_out[(i * k) + c] = found[c].distance;
    }
  });
  return {to_numpy(std::move(ids), in.rows, k), to_numpy(std::move(distances), in.rows, k)};
}

void save(const Index& index, const std::filesystem::path& path) {
  const nb::gil_scoped_release release;
  index.save(path);
}

Index load(const std::filesystem::path& path, bool mmap) {
  const nb::gil_scoped_release release;
  return mmap ? Index::open_mmap(path) : Index::load(path);
}

constexpr const char* index_doc =
    R"(HNSW index over float32 vectors.

metric is "l2" (squared Euclidean), "ip" (negated dot product) or "cosine". capacity is the maximum
number of vectors and is allocated up front. Any number of threads may use one index at once.)";

constexpr const char* add_doc =
    R"(Add one vector per row of `vectors`, a C-contiguous float32 array of shape (n, dims).

ids is an int64 or uint64 array of n distinct ids. ids=None gives row i the id len(index) +
index.removed + i, read once when the call starts. That raises a duplicate-id error if one of those ids is
taken: by your own ids, by a batch that failed part-way, after compacted(), or by another thread
adding with ids=None, or removing, at the same time. So pass explicit, separate ids when several threads add.

tags is a list with one dict per row, for search(filter=...). A value is a str, an int from 0 to
2**64 - 1, or a list of them: {"lang": "en", "topic": ["cats", "dogs"]}. 1 and "1" are different.
Tags can't be changed or read back; remove the vector and add it again.

Array-level mistakes (dtype, shape, ids length, negative ids, no room left) are raised before
anything is added. A bad row (NaN or infinity, a vector that is too large, a duplicate or reserved
id) raises InvalidArgument part-way: rows already added stay, and with threads > 1 they can be any
rows. To finish such a batch, fix the bad rows, add the rows again one at a time under the same ids
and ignore the duplicate-id errors. With ids=None those ids are n0 + row, where n0 is len(index)
+ index.removed from before the failed call, so note it first. This is only safe if nothing else used those ids.

The array is read in place with the GIL released: don't write to it, or to ids, during the call.
threads=1 adds the rows in order, so the same seed gives the same graph. Ctrl-C takes effect only
when the call returns.)";

constexpr const char* remove_doc =
    R"(Remove the vectors with these ids, a 1-D int64 or uint64 array. Returns how many there were.

Ids that aren't in the index, or not yet because another thread is still adding them, are ignored.
Searches that start afterwards don't return the vectors, and the ids can be used again. A removed
vector keeps its slot of capacity and makes searches slower until compacted() leaves it out. An
index that is quantized or from load(mmap=True) is read-only and raises InvalidArgument.)";

constexpr const char* compacted_doc =
    R"(A new index with the same parameters and only the vectors that were not removed.

This builds the whole index again and needs the memory of a second one. Searches on this index
continue meanwhile; adds and removes wait, and then still change this index, not the new one.)";

constexpr const char* search_doc =
    R"(The k nearest vectors to each row of `queries`, a C-contiguous float32 array of shape (n, dims).

Returns (ids, distances), new arrays of shape (n, k), uint64 and float32, closest first. Distances
are smaller-is-closer. A row with fewer than k results is padded with NO_LABEL and inf. ef is the
size of the search's candidate list (at least k is used): larger is more accurate and slower.

filter keeps only vectors whose tags match every key of a dict. A list means any of its values:
{"lang": "en", "year": [2025, 2026]}. An empty dict matches every vector, an empty list none.

threads splits the queries over that many threads and doesn't change the results, unless vectors are
being added at the same time. The queries are read in place with the GIL released: don't write to
them during the call. Ctrl-C takes effect only when the call returns.)";

constexpr const char* save_doc =
    R"(Write the index to one file, replacing what is at `path` all at once.

A crash leaves the old file or the new one, never a mix. `<path>.tmp` is written first, so the disk
needs room for both. Searches in other threads continue; adds wait. Raises IoError (an OSError), or
FormatError if the index keeps its vectors in a file that has been damaged since.)";

constexpr const char* load_doc =
    R"(Read an index that save() wrote.

mmap=False reads and checks the whole file. More vectors can then be added.

mmap=True leaves the float32 vectors, most of the file, on disk: it returns sooner and uses less
memory, but the first searches are slower, and damage to those vectors goes unnoticed (searches may
then return wrong neighbours). The index is read-only.

A quantized (int8) index is read-only either way, and is searched without re-ranking. Don't change
or shorten the file while an index that reads from it exists; replacing it, as save() does, is fine.

Raises IoError (an OSError) if the file can't be read, and FormatError (a ValueError) if it is
damaged or not an index.)";

}  // namespace

// NB_MODULE's signature takes the module by value.
// NOLINTNEXTLINE(performance-unnecessary-value-param)
NB_MODULE(_vindex, m) {
  using nb::literals::operator""_a;

  m.attr("__version__") = VINDEX_VERSION;
  m.attr("NO_LABEL") = vindex::no_label;
  // The object registers the translator; the module keeps the type alive.
  [[maybe_unused]] const nb::exception<InvalidArgument> invalid_argument(m, "InvalidArgument",
                                                                         PyExc_ValueError);
  [[maybe_unused]] const nb::exception<vindex::FormatError> format_error(m, "FormatError",
                                                                         PyExc_ValueError);
  [[maybe_unused]] const nb::exception<vindex::IoError> io_error(m, "IoError", PyExc_OSError);

  nb::class_<Index>(m, "Index", index_doc)
      .def(nb::new_([](std::size_t dims, const std::string& metric, std::size_t capacity,
                       std::size_t max_links, std::size_t ef_construction, std::uint64_t seed) {
             return Index({.dims = dims,
                           .metric = vindex::parse_metric(metric),
                           .m = max_links,
                           .ef_construction = ef_construction,
                           .capacity = capacity,
                           .seed = seed});
           }),
           "dims"_a, "metric"_a = "l2", nb::kw_only(), "capacity"_a, "M"_a = 16,
           "ef_construction"_a = 200, "seed"_a = 100)
      // nb::sig: the arguments are taken as objects (see as_array), the stub should say arrays.
      .def("add", &add, "vectors"_a.none(), "ids"_a = nb::none(), "threads"_a = 1, nb::kw_only(),
           "tags"_a = nb::none(), add_doc,
           nb::sig("def add(self, vectors: numpy.ndarray, ids: numpy.ndarray | None = None, "
                   "threads: int = 1, *, tags: collections.abc.Sequence[dict[str, int | str | "
                   "collections.abc.Sequence[int | str]]] | None = None) -> None"))
      .def("search", &search, "queries"_a.none(), "k"_a, "ef"_a, "threads"_a = 1, nb::kw_only(),
           "filter"_a = nb::none(), search_doc,
           nb::sig("def search(self, queries: numpy.ndarray, k: int, ef: int, threads: int = 1, *, "
                   "filter: dict[str, int | str | collections.abc.Sequence[int | str]] | None = "
                   "None) -> tuple[numpy.ndarray, numpy.ndarray]"))
      .def("remove", &remove_ids, "ids"_a.none(), remove_doc,
           nb::sig("def remove(self, ids: numpy.ndarray) -> int"))
      .def("compacted", &compacted, "threads"_a = 1, compacted_doc)
      .def("save", &save, "path"_a, save_doc)
      .def_static("load", &load, "path"_a, "mmap"_a = false, load_doc)
      .def("__len__", &Index::size)
      .def_prop_ro("removed", &Index::removed,
                   "Removed vectors, which still use capacity until compacted().")
      .def_prop_ro("dims", &Index::dims)
      .def_prop_ro("metric", [](const Index& index) { return vindex::to_string(index.metric()); })
      .def_prop_ro("capacity", &Index::capacity);
}
