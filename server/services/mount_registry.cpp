#include "mount_registry.hpp"

namespace services {

MountRegistry& MountRegistry::Instance() {
  static MountRegistry instance;
  return instance;
}

bool MountRegistry::Add(const MountEntry& entry) {
  for (auto& existing : entries_) {
    if (existing.name == entry.name) {
      // Same name, same container: re-registering is harmless and idempotent.
      if (existing.key == entry.key) return true;
      return false;
    }
  }
  entries_.push_back(entry);
  return true;
}

const MountEntry* MountRegistry::FindByKey(const std::string& key) const {
  for (const auto& entry : entries_)
    if (entry.key == key) return &entry;
  return nullptr;
}

const MountEntry* MountRegistry::FindByName(const std::string& name) const {
  for (const auto& entry : entries_)
    if (entry.name == name) return &entry;
  return nullptr;
}

bool MountRegistry::Remove(const std::string& name) {
  for (auto it = entries_.begin(); it != entries_.end(); ++it) {
    if (it->name == name) {
      entries_.erase(it);
      return true;
    }
  }
  return false;
}

std::vector<MountEntry> MountRegistry::List() const { return entries_; }

void MountRegistry::Clear() { entries_.clear(); }

}  // namespace services
