// Planner check for ADR 0006: scan if matches^2 <= 12 * ef * n, else traverse with a budget of
// `matches` distances and scan if it runs out. Usage: planner <base.fvecs> <query.fvecs> <n> <M>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <future>
#include <numeric>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "distance/distance.hpp"
#include "graph/hnsw.hpp"
#include "graph/visited.hpp"
#include "vindex/data.hpp"
using namespace vindex;
struct Over {};
thread_local std::size_t budget = SIZE_MAX, used = 0;
struct V : graph::GenerationVisited { using GenerationVisited::GenerationVisited;
  bool insert(std::uint32_t i) { const bool fresh = GenerationVisited::insert(i); if (fresh && ++used > budget) throw Over{}; return fresh; } };
using G = graph::HnswGraph<graph::FlatLinkStore, V>;
using Cnt = graph::NoStats;
struct Acc { const std::vector<char>* ok; bool operator()(std::uint32_t i) const noexcept { return (*ok)[i] != 0; } };
int main(int, char** argv) {
  const Matrix<float> base = load_fvecs(argv[1]), qs = load_fvecs(argv[2]);
  const std::size_t n = std::stoul(argv[3]), M = std::stoul(argv[4]), nq = 50;
  G g({.capacity = n, .m = M, .m0 = 2 * M, .ef_construction = 200});
  for (std::uint32_t i = 0; i < n; ++i) g.admit(i);
  g.link(0, base);
  { std::atomic<std::uint32_t> next{1}; std::vector<std::jthread> t; for (int j = 0; j < 8; ++j) t.emplace_back([&] { for (std::uint32_t i; (i = next++) < n;) g.link(i, base); }); }
  std::vector<std::future<std::string>> jobs;
  for (const std::string kind : {"random", "region"}) for (double sel : {0.5, 0.2, 0.1, 0.05, 0.02, 0.005}) jobs.push_back(std::async(std::launch::async, [&, kind, sel] {
    std::mt19937 rng(7); std::vector<std::uint32_t> o(n); std::iota(o.begin(), o.end(), 0U); std::ranges::shuffle(o, rng);
    const auto m = std::size_t(sel * double(n));
    if (kind == "region") { std::vector<float> dp(n); for (std::size_t i = 0; i < n; ++i) dp[i] = distance::distance(Metric::l2, base.row(o[0]), base.row(i)); std::ranges::sort(o, {}, [&](auto i) { return dp[i]; }); }
    std::vector<char> ok(n); for (std::size_t i = 0; i < m; ++i) ok[o[i]] = 1;
    char b[200]; std::snprintf(b, 200, "n=%-7zu M=%-2zu %-6s %4.1f%%", n, M, kind.c_str(), sel * 100); std::string s = b;
    for (std::size_t ef : {10, 32, 64, 200}) { double best = 0, plan = 0; int over = 0; const bool scan = double(m) * double(m) <= 12.0 * double(ef) * double(n);
      double trav = 0;
      for (std::size_t q = 0; q < nq; ++q) { Cnt c; budget = m; used = 0; bool out = false; try { (void)g.search(qs.row(q), 10, ef, base, c, Acc{&ok}); } catch (const Over&) { out = true; }
        trav += out ? double(m) : double(used); over += out; plan += scan ? double(m) : double(used) + (out ? double(m) : 0); best += out ? double(m) : std::min(double(used), double(m)); }
      std::snprintf(b, 200, " | ef%-3zu %s trav%s%7.0f over%3d%% x%.2f", ef, scan ? "scan" : "trav", over ? ">" : "=", trav / nq, over * 100 / int(nq), plan / std::min(double(m) * nq, std::max(best, 1.0))); s += b; }
    return s + "\n"; }));
  for (auto& j : jobs) std::fputs(j.get().c_str(), stdout);
}
