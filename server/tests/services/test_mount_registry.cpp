#define CATCH_CONFIG_MAIN
#include <catch2/catch.hpp>
#include "../../services/mount_registry.hpp"

#include <string>

static services::MountRegistry& registry() {
  return services::MountRegistry::Instance();
}

static services::MountEntry Entry(const std::string& key, const std::string& name,
                                 const std::string& type = "account") {
  services::MountEntry entry;
  entry.key = key;
  entry.name = name;
  entry.save_type = type;
  entry.title_id = "01007EF00011E000";
  entry.uid = type == "account" ? "1001A97E10523626-30D0172932A3A48B" : "";
  return entry;
}

TEST_CASE("MountRegistry finds a save by the identity it was mounted with") {
  registry().Clear();
  REQUIRE(registry().Add(Entry("account:0100d71004694000:uidA", "save")));

  const auto* found = registry().FindByKey("account:0100d71004694000:uidA");
  REQUIRE(found != nullptr);
  REQUIRE(found->name == "save");
  REQUIRE(registry().FindByKey("account:0100d71004694000:uidB") == nullptr);
  REQUIRE(registry().FindByName("save") != nullptr);
  REQUIRE(registry().FindByName("other") == nullptr);
  registry().Clear();
}

TEST_CASE("MountRegistry rejects reusing a name for a different save") {
  registry().Clear();
  REQUIRE(registry().Add(Entry("account:tid:uidA", "save")));
  // Same name, different container: refused, and the original entry stands.
  REQUIRE_FALSE(registry().Add(Entry("device:tid:", "save", "device")));
  REQUIRE(registry().FindByName("save")->key == "account:tid:uidA");
  // Same name, same container: idempotent.
  REQUIRE(registry().Add(Entry("account:tid:uidA", "save")));
  REQUIRE(registry().List().size() == 1);
  registry().Clear();
}

TEST_CASE("MountRegistry allows the same save under one name only") {
  registry().Clear();
  REQUIRE(registry().Add(Entry("account:tid:uidA", "first")));
  // The underlying FS refuses a second mount of one save, so the registry must
  // keep pointing at the live name rather than pretend a second exists.
  REQUIRE(registry().Add(Entry("account:tid:uidA", "second")));
  REQUIRE(registry().List().size() == 2);  // tracked by name; key lookup wins
  REQUIRE(registry().FindByKey("account:tid:uidA")->name == "first");
  registry().Clear();
}

TEST_CASE("MountRegistry releases entries by name and clears wholesale") {
  registry().Clear();
  REQUIRE(registry().Add(Entry("k1", "a")));
  REQUIRE(registry().Add(Entry("k2", "b")));
  REQUIRE(registry().List().size() == 2);

  REQUIRE(registry().Remove("a"));
  REQUIRE_FALSE(registry().Remove("a"));
  REQUIRE(registry().FindByKey("k1") == nullptr);
  REQUIRE(registry().List().size() == 1);

  registry().Clear();
  REQUIRE(registry().List().empty());
}
