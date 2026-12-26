// Distance counts of filtered-search strategies (input for ADR 0006). Usage: strategies <dir> <name> <n>
#include <algorithm>
#include <cstdio>
#include <future>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <string>
#include <vector>
#include "distance/distance.hpp"
#include "graph/hnsw.hpp"
#include "vindex/data.hpp"
using namespace vindex;
using G = graph::HnswGraph<graph::FlatLinkStore, graph::GenerationVisited>;
struct Cnt { std::size_t d = 0; void begin(std::size_t) noexcept {} void distance() noexcept { ++d; }
  void visit() noexcept {} void hop(std::size_t) noexcept {} };
struct Acc { const std::vector<char>* ok; bool operator()(std::uint32_t i) const noexcept { return (*ok)[i] != 0; } };
constexpr std::size_t k = 10;
struct R { double recall, mean, p95; std::size_t ef; double pred = 0; };
int main(int argc, char** argv) {
  const std::string dir = argv[1], name = argv[2]; const std::size_t n = std::stoul(argv[3]);
  Matrix<float> all = load_fvecs(dir + "/" + name + "_base.fvecs");
  const Matrix<float> qs = load_fvecs(dir + "/" + name + "_query.fvecs");
  Matrix<float> base(n, all.dims());
  for (std::size_t i = 0; i < n; ++i) std::ranges::copy(all.row(i), base.row(i).begin());
  constexpr std::size_t nq = 100;
  G g({.capacity = n, .m = 16, .m0 = 32, .ef_construction = 200});
  { for (std::uint32_t i = 0; i < n; ++i) g.admit(i);
    g.link(0, base); std::atomic<std::uint32_t> next{1}; std::vector<std::jthread> t;
    for (int j = 0; j < 6; ++j) t.emplace_back([&] { for (std::uint32_t i; (i = next++) < n;) g.link(i, base); }); }
  auto dist = [&](std::span<const float> a, std::span<const float> b) { return distance::distance(Metric::l2, a, b); };
  auto mean_cost = [&](std::size_t ef) { std::size_t s = 0; for (std::size_t q = 0; q < nq; ++q) { Cnt c; (void)g.search(qs.row(q), k, ef, base, c); s += c.d; } return double(s) / nq; };
  std::printf("n=%zu plain cost by ef:", n);
  for (std::size_t ef : {10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000}) if (ef <= n) std::printf(" %zu:%.0f", ef, mean_cost(ef));
  std::printf("\n%-8s %6s %7s | %-26s | %-26s | %s\n", "tags", "sel", "scan", "traverse ef mean p95", "post-filter ef mean p95", "traverse at ef=64: recall mean max");
  std::vector<std::future<std::string>> jobs;
  for (const std::string kind : {"random", "region"}) for (double sel : {0.5, 0.1, 0.02, 0.005}) jobs.push_back(std::async(std::launch::async, [&, kind, sel] {
    std::vector<char> ok(n); const auto m = std::size_t(sel * double(n)); std::mt19937 rng(7);
    std::vector<std::uint32_t> order(n); std::iota(order.begin(), order.end(), 0U);
    std::ranges::shuffle(order, rng);
    if (kind == "region") { const auto p = order[0]; std::vector<float> dp(n); for (std::size_t i = 0; i < n; ++i) dp[i] = dist(base.row(p), base.row(i));
      std::ranges::sort(order, {}, [&](auto i) { return dp[i]; }); }
    order.resize(m); for (auto i : order) ok[i] = 1;
    std::vector<std::set<std::uint32_t>> gt(nq);
    for (std::size_t q = 0; q < nq; ++q) { std::vector<std::pair<float, std::uint32_t>> c; for (auto i : order) c.emplace_back(dist(qs.row(q), base.row(i)), i); std::ranges::sort(c); for (std::size_t j = 0; j < k; ++j) gt[q].insert(c[j].second); }
    auto run = [&](bool post, std::size_t ef) { std::vector<std::size_t> cost; std::size_t hit = 0;
      for (std::size_t q = 0; q < nq; ++q) { Cnt c; std::vector<graph::Candidate> r;
        if (post) { r = g.search(qs.row(q), ef, ef, base, c); std::erase_if(r, [&](auto& x) { return !ok[x.second]; }); if (r.size() > k) r.resize(k); }
        else r = g.search(qs.row(q), k, ef, base, c, Acc{&ok});
        cost.push_back(c.d); for (auto& x : r) hit += gt[q].count(x.second); }
      std::ranges::sort(cost); return std::tuple{double(hit) / (nq * k), double(std::accumulate(cost.begin(), cost.end(), std::size_t{0})) / nq, cost[95], cost.back()}; };
    std::string a = "none", b = "none"; char buf[200];
    for (double ef = 10; ef <= 640; ef *= 1.26) { auto [r, me, p, mx] = run(false, std::size_t(ef)); if (r >= 0.95) { std::snprintf(buf, 200, "%4zu %7.0f %7zu", std::size_t(ef), me, p); a = buf; break; } }
    for (double ef = 10; ef <= double(n); ef *= 1.26) { auto [r, me, p, mx] = run(true, std::size_t(ef)); if (r >= 0.95) { std::snprintf(buf, 200, "%6zu %7.0f %7zu", std::size_t(ef), me, p); b = buf; break; } }
    auto [r, me, p, mx] = run(false, 64);
    std::snprintf(buf, 200, "%-8s %5.1f%% %7zu | %-26s | %-26s | %.3f %7.0f %7zu\n", kind.c_str(), sel * 100, m, a.c_str(), b.c_str(), r, me, mx); return std::string(buf); }));
  for (auto& j : jobs) std::fputs(j.get().c_str(), stdout);
}
