#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace services {

// A live fsdev mount created by this process through mount_save.
//
// fsdev keeps the device and its IFileSystem session open until the device is
// unmounted, and FS refuses a second mount of the same save data ("2-3")
// regardless of the name used. The registry exists so the server can tell a
// caller *which* name already holds a save instead of surfacing that result,
// and so a client that lost its name can still release the mount.
//
// Key identity is the tuple that selects the container: save type, title id and
// (for account saves) the account uid. It is built by the caller as an opaque
// string, so this header stays free of libnx types and can be unit tested.
//
// Note that a leaked *handle* is not recoverable this way: FS refuses a mount
// with 2-3 and there is no name to unmount. That case needs the module
// restarted, which is why unmount_save must commit and close unconditionally.
struct MountEntry {
  std::string key;        // selects the save container
  std::string name;       // fsdev device name, used as "<name>:/"
  std::string save_type;  // "account" | "device" | "bcat"
  std::string title_id;   // as the caller spelled it, for display
  std::string uid;        // empty for non-account saves
};

class MountRegistry {
 public:
  static MountRegistry& Instance();

  // Records a successful mount. Returns false when the name is already in use
  // by a *different* key, in which case nothing is recorded.
  bool Add(const MountEntry& entry);

  // Returns the entry holding `key`, or nullptr.
  const MountEntry* FindByKey(const std::string& key) const;
  const MountEntry* FindByName(const std::string& name) const;

  // Forgets the mount with this name. Returns true if one was recorded.
  bool Remove(const std::string& name);

  std::vector<MountEntry> List() const;
  void Clear();

 private:
  MountRegistry() = default;
  std::vector<MountEntry> entries_;
};

}  // namespace services
