// JSON bodies, limits, names and the table of errors, without a server (ADR 0016).
#include "api.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <limits>
#include <new>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "errors.hpp"
#include "vindex/error.hpp"

namespace {

using nlohmann::json;
using vindex::InvalidArgument;
using vindex::Metric;
using namespace vindex::server;  // NOLINT(google-build-using-namespace): everything under test

constexpr Limits limits;

/// The message of the InvalidArgument that `f` throws.
template <class F>
std::string refusal(const F& f) {
  try {
    (void)f();
  } catch (const InvalidArgument& e) {
    return e.what();
  }
  return "accepted";
}
std::string params_refusal(std::string_view body) {
  return refusal([&] { return read_params(body, limits); });
}
std::string points_refusal(std::string_view body) {
  return refusal([&] { return read_points(body, 2, limits); });
}
std::string search_refusal(std::string_view body) {
  return refusal([&] { return read_search(body, 2, limits); });
}
/// `n` times `item`, with commas.
std::string repeated(std::string_view item, std::size_t n) {
  std::string out;
  for (std::size_t i = 0; i < n; ++i) {
    out.append(i == 0 ? "" : ",").append(item);
  }
  return out;
}

TEST(ApiParams, ReadsEveryFieldAndDefaults) {
  const auto p = read_params(
      R"({"dims": 3, "capacity": 9, "metric": "cosine", "m": 8, "ef_construction": 50})", limits);
  EXPECT_EQ(p.dims, 3U);
  EXPECT_EQ(p.capacity, 9U);
  EXPECT_EQ(p.metric, Metric::cosine);
  EXPECT_EQ(p.m, 8U);
  EXPECT_EQ(p.ef_construction, 50U);
  const auto defaults = read_params(R"({"dims": 3, "capacity": 9})", limits);
  EXPECT_EQ(defaults.metric, Metric::l2);
  EXPECT_EQ(defaults.m, vindex::IndexParams{}.m);
}

TEST(ApiParams, RefusesWhatIsWrongAndSaysWhere) {
  EXPECT_EQ(params_refusal(R"({"capacity": 9})"), "dims is missing");
  EXPECT_EQ(params_refusal(R"({"dims": 3})"), "capacity is missing");
  EXPECT_EQ(params_refusal(R"({"dims": 3, "capacity": 9, "quantization": "int8"})"),
            "unknown field 'quantization'");
  EXPECT_EQ(params_refusal(R"({"dims": 3, "capacity": 9, "metric": "L2"})"),
            "metric must be 'l2', 'ip' or 'cosine'");
  for (const char* bad : {"0", "-1", "2.0", "\"2\"", "null", "4097", "1e3", "[2]"}) {
    EXPECT_TRUE(params_refusal(std::format(R"({{"dims": {}, "capacity": 9}})", bad))
                    .starts_with("dims must be"))
        << bad;
  }
  EXPECT_EQ(params_refusal(R"({"dims": 4096, "capacity": 9})"), "accepted");
  EXPECT_NE(params_refusal(R"({"dims": 1, "capacity": 4294967295})"), "accepted");
  EXPECT_NE(params_refusal(R"({"dims": 1, "capacity": 9, "m": 1})"), "accepted");
  EXPECT_NE(params_refusal(R"({"dims": 1, "capacity": 9, "m": 1025})"), "accepted");
  EXPECT_NE(params_refusal(R"({"dims": 1, "capacity": 9, "ef_construction": 4097})"), "accepted");
}

TEST(ApiBody, MustBeOneJsonObject) {
  for (const char* bad : {"", "nonsense", "[]", "null", "{", R"({"dims": 1} {})",
                          "{\"a\": \"\xff\"}", R"({"dims": NaN, "capacity": 1})"}) {
    EXPECT_NE(params_refusal(bad), "accepted") << bad;
  }
}

TEST(ApiBody, LimitsNesting) {
  const auto nested = [](std::size_t depth) {
    return R"({"a": )" + std::string(depth - 1, '[') + std::string(depth - 1, ']') + "}";
  };
  EXPECT_EQ(params_refusal(nested(limits.nesting)), "unknown field 'a'");
  EXPECT_EQ(params_refusal(nested(limits.nesting + 1)), "the JSON is nested deeper than 8 levels");
  // Brackets in strings don't count, also behind an escaped quote.
  EXPECT_EQ(params_refusal(R"({"a\"[[[[[[[[[[": "\\", "b": "[[[[[[[[[["})").substr(0, 13),
            "unknown field");
  // Never closed, and much deeper than any stack.
  EXPECT_EQ(params_refusal(std::string(1'000'000, '[')), "the JSON is nested deeper than 8 levels");
}

TEST(ApiPoints, ReadsIdsVectorsAndTags) {
  const Upsert points = read_points(
      R"({"points": [{"id": 18446744073709551614, "vector": [1, -2.5]},
                     {"id": 0, "vector": [0, 0], "tags": {"lang": ["en", "de"], "year": 2025}}]})",
      2, limits);
  ASSERT_EQ(points.size(), 2U);
  EXPECT_EQ(points[0].id, std::numeric_limits<std::uint64_t>::max() - 1);
  EXPECT_EQ(points[0].vector, (std::vector{1.0F, -2.5F}));
  EXPECT_TRUE(points[0].tags.empty());
  ASSERT_EQ(points[1].tags.size(), 3U);
  EXPECT_EQ(points[1].tags[0].key, "lang");
  EXPECT_EQ(points[1].tags[1].value, vindex::TagValue("de"));
  EXPECT_EQ(points[1].tags[2].value, vindex::TagValue(std::uint64_t{2025}));
}

TEST(ApiPoints, RefusesWhatIsWrongAndSaysWhere) {
  const auto second = [](std::string_view point) {
    return points_refusal(
        std::format(R"({{"points": [{{"id": 1, "vector": [1, 2]}}, {}]}})", point));
  };
  EXPECT_EQ(second(R"({"id": 2, "vector": [1, 2]})"), "accepted");
  EXPECT_EQ(second(R"({"vector": [1, 2]})"), "points[1].id is missing");
  EXPECT_EQ(second(R"({"id": 2})"), "points[1].vector is missing");
  EXPECT_EQ(second(R"({"id": 2, "vector": [1]})"),
            "points[1].vector has 1 numbers, the collection has 2 dims");
  EXPECT_EQ(second(R"({"id": 2, "vector": [1, "2"]})"), "points[1].vector[1] is not a number");
  EXPECT_EQ(second(R"({"id": 2, "vector": [1, null]})"), "points[1].vector[1] is not a number");
  EXPECT_EQ(second(R"({"id": 2, "vector": [1, 1e39]})"),
            "points[1].vector[1] is too large for a 32-bit float");
  EXPECT_NE(second(R"({"id": 2, "vector": [1, 1e999]})"), "accepted");
  EXPECT_EQ(second(R"({"id": 2, "vector": {"0": 1, "1": 2}})"),
            "points[1].vector must be an array of numbers");
  EXPECT_EQ(second(R"({"id": 2, "vector": [1, 2], "tag": {}})"), "points[1]: unknown field 'tag'");
  EXPECT_EQ(second(R"({"id": 2, "vector": [1, 2], "tags": []})"),
            "points[1].tags must be an object");
  EXPECT_TRUE(second(R"({"id": 2, "vector": [1, 2], "tags": {"a": -1}})")
                  .starts_with("points[1].tags['a']: values must be"));
  EXPECT_NE(second(R"({"id": 2, "vector": [1, 2], "tags": {"a": [1, [2]]}})"), "accepted");
  EXPECT_EQ(second(R"({"id": 18446744073709551615, "vector": [1, 2]})"),
            "points[1].id: 2^64 - 1 is reserved");
  for (const char* id : {"-1", "1.5", "\"1\"", "18446744073709551616", "true"}) {
    EXPECT_TRUE(second(std::format(R"({{"id": {}, "vector": [1, 2]}})", id))
                    .starts_with("points[1].id must be an integer"))
        << id;
  }
  EXPECT_EQ(second("7"), "points[1] must be an object");
  EXPECT_EQ(points_refusal("{}"), "points must be an array");
  EXPECT_NE(points_refusal(R"({"points": []})"), "accepted");
}

TEST(ApiPoints, LimitsTheBatch) {
  const std::string point = R"({"id":1,"vector":[1,2]})";
  const auto points = [&](std::size_t n) {
    return points_refusal(R"({"points":[)" + repeated(point, n) + "]}");
  };
  EXPECT_EQ(points(limits.batch), "accepted");
  EXPECT_EQ(points(limits.batch + 1), "points must have 1 to 10000 elements (got 10001)");
  const auto ids = [&](std::size_t n) {
    return refusal([&] { return read_ids(R"({"ids":[)" + repeated("7", n) + "]}", limits); });
  };
  EXPECT_EQ(ids(limits.batch), "accepted");
  EXPECT_EQ(ids(limits.batch + 1), "ids must have 1 to 10000 elements (got 10001)");
}

TEST(ApiIds, ReadsThemAndRefusesTheReservedOne) {
  EXPECT_EQ(read_ids(R"({"ids": [3, 0, 3]})", limits), (Remove{3, 0, 3}));
  EXPECT_EQ(refusal([] { return read_ids(R"({"ids": [1, 18446744073709551615]})", limits); }),
            "ids[1]: 2^64 - 1 is reserved");
}

TEST(ApiSearch, ReadsFieldsAndRaisesEfToK) {
  const auto s = read_search(
      R"({"vector": [1, 2], "k": 5, "ef": 80, "filter": {"lang": "en", "year": [1, 2]}})", 2,
      limits);
  EXPECT_EQ(s.k, 5U);
  EXPECT_EQ(s.ef, 80U);
  ASSERT_EQ(s.filter.size(), 2U);
  EXPECT_EQ(s.filter[1].any_of.size(), 2U);
  EXPECT_EQ(read_search(R"({"vector": [1, 2]})", 2, limits).k, 10U);
  EXPECT_EQ(read_search(R"({"vector": [1, 2]})", 2, limits).ef, 64U);
  EXPECT_EQ(read_search(R"({"vector": [1, 2], "k": 200, "ef": 3})", 2, limits).ef, 200U);
  // A list without values matches nothing; that isn't the same as no filter.
  EXPECT_EQ(read_search(R"({"vector": [1, 2], "filter": {"a": []}})", 2, limits).filter.size(), 1U);
}

TEST(ApiSearch, LimitsKAndEf) {
  EXPECT_EQ(search_refusal(R"({"vector": [1, 2], "k": 1000, "ef": 4096})"), "accepted");
  EXPECT_EQ(search_refusal(R"({"vector": [1, 2], "k": 1001})"),
            "k must be from 1 to 1000 (got 1001)");
  EXPECT_EQ(search_refusal(R"({"vector": [1, 2], "ef": 4097})"),
            "ef must be from 1 to 4096 (got 4097)");
  EXPECT_NE(search_refusal(R"({"vector": [1, 2], "k": 0})"), "accepted");
  EXPECT_EQ(search_refusal(R"({"vector": [1, 2], "efs": 100})"), "unknown field 'efs'");
  EXPECT_EQ(search_refusal(R"({"k": 1})"), "vector is missing");
}

TEST(ApiAnswers, KeepIdsAndDistancesExact) {
  const std::vector<vindex::Neighbor> found{{.label = 18446744073709551614U, .distance = 0.1F},
                                            {.label = 0, .distance = -2.0F}};
  const json answer = json::parse(results_json(found));
  ASSERT_EQ(answer["results"].size(), 2U);
  EXPECT_EQ(answer["results"][0]["id"].get<std::uint64_t>(), 18446744073709551614U);
  EXPECT_EQ(answer["results"][0]["distance"].get<float>(), 0.1F);
  EXPECT_EQ(results_json({}), R"({"results":[]})");
}

TEST(ApiAnswers, ErrorsAreValidJsonWhateverTheMessage) {
  const ApiError error{.status = 400, .code = "invalid_request", .message = "bad \"\xff\"\n"};
  const json answer = json::parse(error_json(error, "abc"));
  EXPECT_EQ(answer["error"]["code"], "invalid_request");
  EXPECT_EQ(answer["request_id"], "abc");
}

TEST(ApiErrors, FollowTheTable) {
  const auto of = [](const auto& e) { return api_error(std::make_exception_ptr(e)); };
  EXPECT_EQ(of(InvalidArgument("x")).status, 400);
  EXPECT_EQ(of(Unavailable("x")).code, "compacting");
  EXPECT_EQ(of(Unavailable("x")).status, 503);
  EXPECT_TRUE(of(Unavailable("x")).retry_later);
  EXPECT_EQ(of(WritesStopped("x")).code, "writes_stopped");
  EXPECT_EQ(of(WritesStopped("x")).status, 503);
  EXPECT_FALSE(of(WritesStopped("x")).retry_later);
  EXPECT_EQ(of(CollectionFull("x")).code, "collection_full");
  EXPECT_EQ(of(CollectionFull("x")).status, 507);
  EXPECT_EQ(of(vindex::IoError("x")).code, "storage_failed");
  EXPECT_EQ(of(RequestError({.status = 409, .code = "exists", .message = "m"})).code, "exists");
  // What went wrong inside is for the log only.
  EXPECT_EQ(of(std::bad_alloc()).status, 500);
  EXPECT_EQ(of(vindex::FormatError("/secret/path")).message.find("secret"), std::string::npos);
}

TEST(ApiNames, AreSafeDirectoryNames) {
  for (const char* good : {"a", "0", "docs", "my-docs_2"}) {
    EXPECT_TRUE(valid_name(good)) << good;
  }
  EXPECT_TRUE(valid_name(std::string(64, 'a')));
  EXPECT_FALSE(valid_name(std::string(65, 'a')));
  for (const char* bad :
       {"", ".", "..", "../x", "a/b", "a.b", "A", "-a", "_a", "a b", "a%2Fb", "\xc3\xa9", "a\n"}) {
    EXPECT_FALSE(valid_name(bad)) << bad;
  }
  EXPECT_FALSE(valid_name(std::string_view("a\0b", 3)));
}

TEST(ApiNames, TargetsAreCheckedBeforeTheyAreDecoded) {
  for (const char* good : {"/health", "/collections/a", "/collections/a/points", "/x%2Fy"}) {
    EXPECT_TRUE(valid_target(good)) << good;
  }
  for (const char* bad : {"/collections/", "/collections//points", "/collections/a/",
                          "/collections/../x", "/collections/..%2Fx/points", "/collections/a%2Fb",
                          "/collections/a%00b/points", "/collections/a?x=1", "/collections/A"}) {
    EXPECT_FALSE(valid_target(bad)) << bad;
  }
}

}  // namespace
