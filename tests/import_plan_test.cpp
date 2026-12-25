#include "common/library/import.h"
#include <doctest/doctest.h>

using namespace venture;

namespace {
struct PlanSource final : import::Source {
  PlanSource() {
    manifest.package = "com.example.game";
    manifest.version_code = 17;
    apk = {"picked.apk", 128, "base"};
  }
  std::string spec() const override { return {}; }
  std::string describe() const override { return {}; }
  void read_from(const import::SourceFile &, std::uint64_t,
                 const std::function<void(std::span<const std::uint8_t>)> &, std::stop_token) const override {
    FAIL("Planning should not read the source");
  }
};
}  // namespace

TEST_CASE("catalog import matches name and size before taking the first eligible source") {
  PlanSource source;
  source.data = {{"SOUND", 7}, {"sound", 8}, {"Sound", 8}, {"TEXT", 9},
                 {"extra", 10}, {"PICKED.APK", 11}, {"last", 12}};
  meta::Plan catalog;
  catalog.files = {{"1", "store.apk", {}, "apk", 256},
                   {"2", "Sound", {}, "asset", 8, false},
                   {"3", "text", {}, "asset", 3},
                   {"4", "missing", {}, "asset", 9, false},
                   {"5", "sound", {}, "asset", 7}};
  catalog.files.front().sha256 = "from catalog";
  auto result = import::plan(catalog, source);
  REQUIRE(result.plan.files.size() == 7);
  REQUIRE(result.steps.size() == 6);
  CHECK(result.steps[0].from == &source.apk);
  CHECK(result.steps[0].file.size == 128);
  CHECK(result.steps[0].file.sha256.empty());
  CHECK(result.steps[1].from == &source.data[1]);
  CHECK(result.steps[2].from == nullptr);
  CHECK(result.steps[2].file.name == "text");
  CHECK(result.steps[3].from == &source.data[0]);
  CHECK(result.steps[4].from == &source.data[4]);
  CHECK_FALSE(result.steps[4].file.required);
  CHECK(result.steps[5].from == &source.data[6]);
}

TEST_CASE("small catalogs keep unlisted files in order and reserve both APK names") {
  PlanSource source;
  meta::Plan catalog;
  catalog.files = {{"1", "base.apk", {}, "apk", 128}, {"2", "MAIN.OBB", {}, "obb", 7}};
  auto missing = import::plan(catalog, source);
  REQUIRE(missing.steps.size() == 2);
  CHECK(missing.steps[1].from == nullptr);

  source.data = {{"main.obb", 7}, {"PICKED.APK", 1}, {"Base.Apk", 2}, {"main.obb", 6}};
  for (unsigned i = 0; i < 1024; ++i)
    source.data.push_back({"extra-" + std::to_string(i / 2), i});
  auto result = import::plan(catalog, source);
  REQUIRE(result.plan.files.size() == 1026);
  REQUIRE(result.steps.size() == 1026);
  CHECK(result.steps[0].from == &source.apk);
  CHECK(result.steps[1].from == &source.data.front());
  for (std::size_t i = 2; i < result.steps.size(); ++i) {
    CHECK(result.steps[i].from == &source.data[i + 2]);
    CHECK_FALSE(result.plan.files[i].required);
    CHECK(result.plan.files[i].size == i - 2);
  }
}

TEST_CASE("optional catalog assets need a matching local file and can share a provider") {
  PlanSource source;
  meta::Plan catalog;
  catalog.files.push_back({"1", "base.apk", {}, "apk", 128});
  for (unsigned i = 0; i < 1024; ++i)
    catalog.files.push_back({std::to_string(i + 2), "locale-" + std::to_string(i), {}, "asset", 64, false});
  catalog.files.push_back({"1026", "LOCALE-7", {}, "asset", 64, false});
  CHECK(import::plan(catalog, source).steps.size() == 1);
  source.data = {{"Locale-7", 64}, {"locale-8", 63}};
  auto result = import::plan(catalog, source);
  REQUIRE(result.steps.size() == 3);
  CHECK(result.steps[1].file.id == "9");
  CHECK(result.steps[2].file.id == "1026");
  CHECK(result.steps[1].from == &source.data[0]);
  CHECK(result.steps[2].from == &source.data[0]);
}

TEST_CASE("local import preserves exact spelling, duplicate order and expansion classification") {
  PlanSource source;
  source.data = {{"com.example.GAME.APK", 13}, {"Set", 5}, {"set", 6}, {"Set", 5},
                 {"main.9.com.example.game.obb", 100}};
  auto result = import::local_plan(source, "42");
  CHECK(result.plan.local);
  CHECK(result.plan.app_id == "42");
  CHECK(result.plan.version == "17");
  REQUIRE(result.plan.files.size() == 5);
  REQUIRE(result.steps.size() == 7);
  CHECK(result.steps[0].from == &source.apk);
  CHECK(result.steps[0].file.name == "com.example.game.apk");
  CHECK(result.steps[1].from == &source.data[1]);
  CHECK(result.steps[2].from == &source.data[3]);
  CHECK(result.steps[3].from == &source.data[2]);
  CHECK(result.steps[4].from == &source.data[1]);
  CHECK(result.steps[5].from == &source.data[3]);
  CHECK(result.steps[6].from == &source.data[4]);
  CHECK(result.steps[6].file.kind == "obb");
}

TEST_CASE("import plans keep provider pointers and catalog order for large asset sets") {
  PlanSource source;
  meta::Plan catalog;
  for (unsigned i = 0; i < 1024; ++i)
    source.data.push_back({"file-" + std::to_string(i), 1 + i});
  for (auto it = source.data.rbegin(); it != source.data.rend(); ++it)
    catalog.files.push_back({{}, it->name, {}, "asset", it->size});
  auto matched = import::plan(catalog, source);
  auto local = import::local_plan(source);
  REQUIRE(matched.steps.size() == source.data.size());
  REQUIRE(local.steps.size() == source.data.size() + 1);
  for (std::size_t i = 0; i < source.data.size(); ++i) {
    CHECK(matched.steps[i].from == &source.data[source.data.size() - i - 1]);
    CHECK(local.steps[i + 1].from == &source.data[i]);
  }
}
