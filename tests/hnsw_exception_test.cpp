// Exception safety of HnswGraph::insert (review finding, M2a): if anything throws while an insert
// is being prepared (e.g. std::bad_alloc), the graph is unchanged and stays usable. Faults are
// injected through the Visited policy, which every search calls.
#include <gtest/gtest.h>

#include <cstdint>
#include <stdexcept>
#include <vector>

#include "graph/hnsw.hpp"
#include "graph_invariants.hpp"

namespace {

using vindex::Matrix;
using vindex::Metric;
using vindex::graph::FlatLinkStore;
using vindex::graph::GenerationVisited;
using vindex::graph::GraphParams;

struct InjectedFault : std::runtime_error {
  InjectedFault() : std::runtime_error("injected fault") {}
};

// GenerationVisited that throws on the Nth insert() call while armed.
class FaultyVisited {
 public:
  explicit FaultyVisited(std::size_t capacity = 0) : inner_(capacity) {}
  void resize(std::size_t capacity) { inner_.resize(capacity); }
  void reset() noexcept { inner_.reset(); }
  bool insert(std::uint32_t id) {
    if (countdown > 0) {
      --countdown;
      if (countdown == 0) {
        throw InjectedFault();
      }
    }
    return inner_.insert(id);
  }
  [[nodiscard]] bool contains(std::uint32_t id) const noexcept { return inner_.contains(id); }
  static inline std::size_t countdown = 0;  // 0 = disarmed

 private:
  GenerationVisited inner_;
};

using Graph = vindex::graph::HnswGraph<FlatLinkStore, FaultyVisited>;

Matrix<float> grid(std::uint32_t n) {
  Matrix<float> v(n, 2);
  for (std::uint32_t i = 0; i < n; ++i) {
    v.row(i)[0] = static_cast<float>(i % 7);
    v.row(i)[1] = static_cast<float>(i % 5);
  }
  return v;
}

TEST(HnswExceptionSafety, FailedInsertLeavesGraphUnchanged) {
  constexpr std::uint32_t n = 120;
  const Matrix<float> v = grid(n);
  const GraphParams p{.capacity = n,
                      .m = 2,
                      .m0 = 4,
                      .ef_construction = 8,
                      .seed = 3,
                      .metric = Metric::l2,
                      .child_cap = 0};
  Graph g(p);
  std::uint32_t inserted = 0;
  std::size_t faults = 0;
  // Every 4th insert fails partway through its searches (the fault position varies), and is then
  // retried. Each failure must leave the graph exactly as valid as before.
  for (std::size_t attempt = 0; inserted < n; ++attempt) {
    FaultyVisited::countdown = attempt % 4 == 3 ? 1 + ((attempt * 7) % 23) : 0;
    try {
      g.insert(inserted, v);
      ++inserted;
    } catch (const InjectedFault&) {
      ++faults;
    }
    FaultyVisited::countdown = 0;
    ASSERT_EQ(g.size(), inserted);
    ASSERT_EQ(vindex::test::check_invariants(g), "") << "after attempt " << attempt;
  }
  EXPECT_GT(faults, 10U);
}

}  // namespace
