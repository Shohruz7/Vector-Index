// Exception safety of HnswGraph::insert (M2a review): if anything throws while an insert is being
// prepared (e.g. std::bad_alloc), the graph is unchanged and stays usable. Faults are injected
// through a Visited policy that every search calls. Checked for every link store and visited set
// (M2b review), and the variants must stay identical across the same fault schedule.
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include "graph/hnsw.hpp"
#include "graph_compare.hpp"
#include "graph_invariants.hpp"

namespace {

using vindex::Matrix;
using vindex::Metric;
using vindex::graph::BitsetVisited;
using vindex::graph::FlatLinkStore;
using vindex::graph::GenerationVisited;
using vindex::graph::GraphParams;
using vindex::graph::HnswGraph;
using vindex::graph::NestedLinkStore;
using vindex::graph::UnorderedSetVisited;

struct InjectedFault : std::runtime_error {
  InjectedFault() : std::runtime_error("injected fault") {}
};

// Shared by every FaultyVisited instantiation: the next visited-set insert() call that brings it
// to zero throws. 0 = disarmed.
struct FaultClock {
  static inline std::size_t countdown = 0;
};

// Wraps a real visited set; throws InjectedFault on the scheduled insert() call.
template <class Inner>
class FaultyVisited {
 public:
  explicit FaultyVisited(std::size_t capacity = 0) : inner_(capacity) {}
  void reset() noexcept { inner_.reset(); }
  bool insert(std::uint32_t id) {
    if (FaultClock::countdown > 0) {
      --FaultClock::countdown;
      if (FaultClock::countdown == 0) {
        throw InjectedFault();
      }
    }
    return inner_.insert(id);
  }

 private:
  Inner inner_;
};

constexpr std::uint32_t n = 120;

Matrix<float> grid() {
  Matrix<float> v(n, 2);
  for (std::uint32_t i = 0; i < n; ++i) {
    v.row(i)[0] = static_cast<float>(i % 7);
    v.row(i)[1] = static_cast<float>(i % 5);
  }
  return v;
}

const GraphParams params{.capacity = n,
                         .m = 2,
                         .m0 = 4,
                         .ef_construction = 8,
                         .seed = 3,
                         .metric = Metric::l2,
                         .child_cap = 0};

// Inserts all n nodes; every 4th attempt fails partway through its searches (at a varying
// position) and is retried. After every attempt the graph must be exactly as valid as before.
// Returns the number of faults injected.
template <class G>
std::size_t build_with_faults(G& g, const Matrix<float>& v) {
  std::uint32_t inserted = 0;
  std::size_t faults = 0;
  for (std::size_t attempt = 0; inserted < n; ++attempt) {
    FaultClock::countdown = attempt % 4 == 3 ? 1 + ((attempt * 7) % 23) : 0;
    try {
      g.insert(inserted, v);
      ++inserted;
    } catch (const InjectedFault&) {
      ++faults;
    }
    FaultClock::countdown = 0;
    EXPECT_EQ(g.size(), inserted);
    const std::string err = vindex::test::check_invariants(g);
    if (!err.empty()) {
      ADD_FAILURE() << "after attempt " << attempt << ": " << err;
      break;
    }
  }
  return faults;
}

template <class G>
class HnswExceptionSafety : public ::testing::Test {};
using AllCombinations =
    ::testing::Types<HnswGraph<FlatLinkStore, FaultyVisited<GenerationVisited>>,
                     HnswGraph<FlatLinkStore, FaultyVisited<BitsetVisited>>,
                     HnswGraph<FlatLinkStore, FaultyVisited<UnorderedSetVisited>>,
                     HnswGraph<NestedLinkStore, FaultyVisited<GenerationVisited>>,
                     HnswGraph<NestedLinkStore, FaultyVisited<BitsetVisited>>,
                     HnswGraph<NestedLinkStore, FaultyVisited<UnorderedSetVisited>>>;
TYPED_TEST_SUITE(HnswExceptionSafety, AllCombinations);

TYPED_TEST(HnswExceptionSafety, FailedInsertLeavesGraphUnchanged) {
  const Matrix<float> v = grid();
  TypeParam g(params);
  EXPECT_GT(build_with_faults(g, v), 10U);
}

TYPED_TEST(HnswExceptionSafety, SameFaultScheduleBuildsTheSameGraphInEveryVariant) {
  // Faults are counted per visited-set insert() call, which is the same in every variant while
  // their graphs are the same; so the same schedule must give identical graphs, including the
  // retries (which draw a new level, higher or lower than the failed attempt's).
  const Matrix<float> v = grid();
  HnswGraph<FlatLinkStore, FaultyVisited<GenerationVisited>> ref(params);
  TypeParam g(params);
  const std::size_t ref_faults = build_with_faults(ref, v);
  EXPECT_EQ(build_with_faults(g, v), ref_faults);
  std::vector<vindex::test::Probe> probes;
  for (std::uint32_t q = 0; q < n; q += 17) {
    probes.push_back({{v.row(q).begin(), v.row(q).end()}, 5, 8});
  }
  EXPECT_EQ(vindex::test::graph_diff(ref, g, v, probes), "");
}

}  // namespace
