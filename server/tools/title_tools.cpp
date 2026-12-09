#include "title_tools.hpp"
#include "tool_registry.hpp"
#include "tool_util.hpp"
#include "../services/mount_registry.hpp"
#include <switch.h>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace tools {

static bool kInstalledGamesRegistered =
    ToolRegistry::Instance().Register(std::make_unique<InstalledGamesTool>());
static bool kMountSaveRegistered =
    ToolRegistry::Instance().Register(std::make_unique<MountSaveTool>());
static bool kUnmountSaveRegistered =
    ToolRegistry::Instance().Register(std::make_unique<UnmountSaveTool>());
static bool kListMountsRegistered =
    ToolRegistry::Instance().Register(std::make_unique<ListMountsTool>());
static bool kUnmountAllRegistered =
    ToolRegistry::Instance().Register(std::make_unique<UnmountAllTool>());
static bool kListSaveDataRegistered =
    ToolRegistry::Instance().Register(std::make_unique<ListSaveDataTool>());

// ---- InstalledGamesTool -----------------------------------------------------

std::string InstalledGamesTool::Name() const { return "list_installed_games"; }

std::string InstalledGamesTool::Description() const {
  return "Lists all games shown on the homescreen with their title IDs and names. "
         "Includes installed titles and game cards (even if ejected).";
}

nlohmann::json InstalledGamesTool::InputSchema() const {
  return {
    {"type", "object"},
    {"properties", nlohmann::json::object()},
    {"required", nlohmann::json::array()}
  };
}

ToolResult InstalledGamesTool::Execute(const nlohmann::json&) {
  Result rc = nsInitialize();
  if (R_FAILED(rc)) {
    return {"nsInitialize failed: " + FmtRc(rc), true};
  }

  std::vector<NsApplicationRecord> records;
  s32 offset = 0;
  while (true) {
    NsApplicationRecord batch[32];
    s32 count = 0;
    rc = nsListApplicationRecord(batch, 32, offset, &count);
    if (R_FAILED(rc) || count == 0) break;
    for (s32 i = 0; i < count; i++) {
      records.push_back(batch[i]);
    }
    offset += count;
  }

  auto ctrl = std::make_unique<NsApplicationControlData>();
  std::string result;
  char line[320];

  snprintf(line, sizeof(line), "%-16s  %s\n", "Title ID", "Name");
  result += line;
  snprintf(line, sizeof(line), "%-16s  %s\n",
           "----------------", "------------------------------------------------");
  result += line;

  for (const auto& rec : records) {
    const char* name = "(unknown)";
    char name_buf[0x201] = {};
    u64 actual_size = 0;
    if (R_SUCCEEDED(nsGetApplicationControlData(NsApplicationControlSource_Storage,
                                                rec.application_id, ctrl.get(),
                                                sizeof(NsApplicationControlData),
                                                &actual_size))) {
      NacpLanguageEntry* lang = nullptr;
      if (R_SUCCEEDED(nsGetApplicationDesiredLanguage(&ctrl->nacp, &lang)) && lang && lang->name[0]) {
        memcpy(name_buf, lang->name, sizeof(name_buf) - 1);
        name = name_buf;
      }
    }
    snprintf(line, sizeof(line), "%016llX  %s\n",
             (unsigned long long)rec.application_id, name);
    result += line;
  }

  nsExit();
  return {result, false};
}

// ---- MountSaveTool ----------------------------------------------------------

std::string MountSaveTool::Name() const { return "mount_save"; }

// FS returns 2-3 when the save data is already mounted in this process, which
// gives a caller nothing to act on. Name it.
static std::string DescribeMountFailure(Result rc) {
  if (R_VALUE(rc) == 3) {
    return "this save data is already mounted in this process (fs 2-3). "
           "fsdev keeps one mount per save; call list_mounts to see the live "
           "name, use that name, or unmount_save/unmount_all first";
  }
  return "fsdevMount failed: " + FmtRc(rc);
}

// Identity of the container a mount refers to. Two mount_save calls with the
// same tuple open the same FsFileSystem, which FS refuses to do twice.
static std::string MountKey(const std::string& save_type, u64 title_id,
                            const std::string& uid) {
  char buf[64];
  snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)title_id);
  return save_type + ":" + buf + ":" + uid;
}

std::string MountSaveTool::Description() const {
  return "Mounts a save data container so it can be accessed via fs_list_dir/fs_read_file/fs_write_file "
         "using the mount name as the path prefix (e.g. \"save:/\"). "
         "save_type: \"account\" (per-user, requires uid), \"device\" (shared across users), \"bcat\" (BCAT delivery cache).";
}

nlohmann::json MountSaveTool::InputSchema() const {
  return {
    {"type", "object"},
    {"properties", {
      {"title_id",    {{"type","string"},{"description","Title ID hex, e.g. \"01007EF00011E000\""}}},
      {"save_type",   {{"type","string"},{"enum", nlohmann::json::array({"account","device","bcat"})}}},
      {"uid",         {{"type","string"},{"description","Account UID (required for account saves), e.g. \"XXXXXXXXXXXXXXXX-XXXXXXXXXXXXXXXX\""}}},
      {"mount_name",  {{"type","string"},{"description","Mount point name (default: \"save\"). Use as \"<name>:/\" path prefix."}}}
    }},
    {"required", {"title_id", "save_type"}}
  };
}

ToolResult MountSaveTool::Execute(const nlohmann::json& arguments) {
  if (!arguments.contains("title_id") || !arguments["title_id"].is_string()) {
    return {"title_id required (string)", true};
  }
  if (!arguments.contains("save_type") || !arguments["save_type"].is_string()) {
    return {"save_type required (\"account\", \"device\", or \"bcat\")", true};
  }

  const u64 title_id = strtoull(
      arguments["title_id"].get<std::string>().c_str(), nullptr, 16);
  const std::string save_type = arguments["save_type"].get<std::string>();
  const std::string name = arguments.value("mount_name", "save");
  const std::string uid_text =
      arguments.contains("uid") && arguments["uid"].is_string()
          ? arguments["uid"].get<std::string>() : std::string();

  // Idempotent: this exact save is already mounted. Say where, rather than
  // failing with fs 2-3 or silently creating a second device for it.
  const std::string key = MountKey(save_type, title_id, uid_text);
  if (const auto* existing = services::MountRegistry::Instance().FindByKey(key)) {
    if (existing->name == name) {
      // Asked for the name it is already mounted under: nothing to do.
      return {"Already mounted as " + name + ":/ — use \"" + name + ":/\" paths.", false};
    }
    return {"this save is already mounted as \"" + existing->name + ":/\" — fsdev "
            "holds one mount per save, so use that name or unmount it first", true};
  }

  Result rc;
  if (save_type == "account") {
    if (!arguments.contains("uid") || !arguments["uid"].is_string()) {
      return {"uid required for account saves", true};
    }

    const std::string uid_str = arguments["uid"].get<std::string>();
    AccountUid uid{};
    if (sscanf(uid_str.c_str(), "%016llx-%016llx",
               (unsigned long long*)&uid.uid[0],
               (unsigned long long*)&uid.uid[1]) != 2) {
      return {"uid format invalid — expected XXXXXXXXXXXXXXXX-XXXXXXXXXXXXXXXX", true};
    }

    rc = fsdevMountSaveData(name.c_str(), title_id, uid);
  } else if (save_type == "device") {
    rc = fsdevMountDeviceSaveData(name.c_str(), title_id);
  } else if (save_type == "bcat") {
    rc = fsdevMountBcatSaveData(name.c_str(), title_id);
  } else {
    return {"save_type must be \"account\", \"device\", or \"bcat\"", true};
  }

  if (R_FAILED(rc)) {
    return {DescribeMountFailure(rc), true};
  }

  auto& registry = services::MountRegistry::Instance();
  services::MountEntry entry;
  entry.key = MountKey(save_type, title_id, uid_text);
  entry.name = name;
  entry.save_type = save_type;
  entry.title_id = arguments["title_id"].get<std::string>();
  entry.uid = uid_text;
  if (!registry.Add(entry)) {
    // The name belongs to a different container: undo our own mount rather
    // than leave an untracked device behind.
    fsdevUnmountDevice(name.c_str());
    return {"mount name \"" + name + "\" is already used by a different save", true};
  }

  char buf[192];
  snprintf(buf, sizeof(buf), "Mounted as %s:/ — use fs_list_dir/fs_read_file with \"%s:/\" paths.",
           name.c_str(), name.c_str());
  return {buf, false};
}

// ---- UnmountSaveTool --------------------------------------------------------

std::string UnmountSaveTool::Name() const { return "unmount_save"; }

std::string UnmountSaveTool::Description() const {
  return "Unmounts a previously mounted save data container.";
}

nlohmann::json UnmountSaveTool::InputSchema() const {
  return {
    {"type", "object"},
    {"properties", {
      {"mount_name", {{"type","string"},{"description","Mount point name to unmount (default: \"save\")"}}}
    }},
    {"required", nlohmann::json::array()}
  };
}

ToolResult UnmountSaveTool::Execute(const nlohmann::json& arguments) {
  const std::string name = arguments.value("mount_name", "save");
  if (fsdevUnmountDevice(name.c_str()) < 0) {
    const bool tracked = services::MountRegistry::Instance().FindByName(name) != nullptr;
    if (tracked) services::MountRegistry::Instance().Remove(name);
    return {"failed to unmount \"" + name + "\" — not mounted?" +
            (tracked ? std::string(" (it was tracked; entry dropped)") : std::string()), true};
  }
  services::MountRegistry::Instance().Remove(name);
  return {"Unmounted " + name + ":/", false};
}

// ---- ListMountsTool ---------------------------------------------------------

std::string ListMountsTool::Name() const { return "list_mounts"; }

std::string ListMountsTool::Description() const {
  return "Lists the save data mounts this server currently holds, with the name to use as a path "
         "prefix. FS allows only one mount per save, so a mount left behind by an aborted client "
         "blocks later mounts of that save until it is released here.";
}

nlohmann::json ListMountsTool::InputSchema() const {
  return {{"type", "object"}, {"properties", nlohmann::json::object()},
          {"required", nlohmann::json::array()}};
}

ToolResult ListMountsTool::Execute(const nlohmann::json&) {
  const auto entries = services::MountRegistry::Instance().List();
  if (entries.empty()) return {"No save data mounts are held.", false};

  std::string out = "Mount      Type     Title ID          UID\n";
  out += "---------  -------  ----------------  ----------------------------------\n";
  char line[256];
  for (const auto& entry : entries) {
    snprintf(line, sizeof(line), "%-9s  %-7s  %-16s  %s\n", entry.name.c_str(),
             entry.save_type.c_str(), entry.title_id.c_str(),
             entry.uid.empty() ? "-" : entry.uid.c_str());
    out += line;
  }
  return {out, false};
}

// ---- UnmountAllTool ---------------------------------------------------------

std::string UnmountAllTool::Name() const { return "unmount_all"; }

std::string UnmountAllTool::Description() const {
  return "Unmounts every save data mount this server holds, committing each one first so its "
         "journal is not discarded. Use this to recover when a client died between mount_save "
         "and unmount_save.";
}

nlohmann::json UnmountAllTool::InputSchema() const {
  return {{"type", "object"}, {"properties", nlohmann::json::object()},
          {"required", nlohmann::json::array()}};
}

ToolResult UnmountAllTool::Execute(const nlohmann::json&) {
  const auto entries = services::MountRegistry::Instance().List();
  if (entries.empty()) return {"No save data mounts to release.", false};

  std::string out;
  char line[224];
  for (const auto& entry : entries) {
    const Result commit_rc = fsdevCommitDevice(entry.name.c_str());
    const Result unmount_rc = fsdevUnmountDevice(entry.name.c_str());
    snprintf(line, sizeof(line), "%s:/ %s (commit %s)\n", entry.name.c_str(),
             R_SUCCEEDED(unmount_rc) ? "released" : "FAILED",
             R_SUCCEEDED(commit_rc) ? "ok" : FmtRc(commit_rc).c_str());
    out += line;
    if (R_SUCCEEDED(unmount_rc)) {
      services::MountRegistry::Instance().Remove(entry.name);
    }
  }
  return {out, false};
}

// ---- ListSaveDataTool -------------------------------------------------------

std::string ListSaveDataTool::Name() const { return "list_save_data"; }

std::string ListSaveDataTool::Description() const {
  return "Lists save data containers present on the system. "
         "Optionally filter by save_type (\"account\", \"device\", or \"bcat\") and/or title_id.";
}

nlohmann::json ListSaveDataTool::InputSchema() const {
  return {
    {"type", "object"},
    {"properties", {
      {"save_type", {{"type","string"},{"enum", nlohmann::json::array({"account","device","bcat"})},
                    {"description","Filter by save type. Omit to list all types."}}},
      {"title_id",  {{"type","string"},{"description","Filter by title ID hex, e.g. \"01007EF00011E000\""}}}
    }},
    {"required", nlohmann::json::array()}
  };
}

static const char* SaveTypeName(u8 type) {
  switch (type) {
    case FsSaveDataType_Account:    return "Account";
    case FsSaveDataType_Bcat:       return "Bcat";
    case FsSaveDataType_Device:     return "Device";
    case FsSaveDataType_Temporary:  return "Temporary";
    case FsSaveDataType_Cache:      return "Cache";
    case FsSaveDataType_System:     return "System";
    case FsSaveDataType_SystemBcat: return "SystemBcat";
    default:                        return "Unknown";
  }
}

ToolResult ListSaveDataTool::Execute(const nlohmann::json& arguments) {
  bool filter_type = false;
  u8 type_val = 0;
  if (arguments.contains("save_type") && arguments["save_type"].is_string()) {
    const std::string t = arguments["save_type"].get<std::string>();
    filter_type = true;
    if      (t == "account") type_val = FsSaveDataType_Account;
    else if (t == "device")  type_val = FsSaveDataType_Device;
    else if (t == "bcat")    type_val = FsSaveDataType_Bcat;
    else return {"save_type must be \"account\", \"device\", or \"bcat\"", true};
  }

  bool filter_title = false;
  u64 title_id = 0;
  if (arguments.contains("title_id") && arguments["title_id"].is_string()) {
    title_id = strtoull(arguments["title_id"].get<std::string>().c_str(), nullptr, 16);
    filter_title = true;
  }

  FsSaveDataInfoReader reader{};
  Result rc;

  if (filter_type || filter_title) {
    FsSaveDataFilter filter = {};
    if (filter_type) {
      filter.filter_by_save_data_type = true;
      filter.attr.save_data_type = type_val;
    }
    if (filter_title) {
      filter.filter_by_application_id = true;
      filter.attr.application_id = title_id;
    }
    rc = fsOpenSaveDataInfoReaderWithFilter(&reader, FsSaveDataSpaceId_All, &filter);
  } else {
    rc = fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_All);
  }

  if (R_FAILED(rc)) {
    return {"fsOpenSaveDataInfoReader failed: " + FmtRc(rc), true};
  }

  std::string result;
  char line[128];

  snprintf(line, sizeof(line), "%-9s  %-16s  %-33s  %s\n",
           "Type", "Title ID", "UID", "Size");
  result += line;
  snprintf(line, sizeof(line), "%-9s  %-16s  %-33s  %s\n",
           "---------", "----------------", "---------------------------------", "----------");
  result += line;

  FsSaveDataInfo info;
  s64 total;
  while (true) {
    rc = fsSaveDataInfoReaderRead(&reader, &info, 1, &total);
    if (R_FAILED(rc) || total == 0) break;

    char uid_str[34] = "(none)";
    if (accountUidIsValid(&info.uid)) {
      snprintf(uid_str, sizeof(uid_str), "%016llX-%016llX",
               (unsigned long long)info.uid.uid[0],
               (unsigned long long)info.uid.uid[1]);
    }

    snprintf(line, sizeof(line), "%-9s  %016llX  %-33s  %llu\n",
             SaveTypeName(info.save_data_type),
             (unsigned long long)info.application_id,
             uid_str,
             (unsigned long long)info.size);
    result += line;
  }

  fsSaveDataInfoReaderClose(&reader);

  if (result.find('\n') == result.rfind('\n')) {
    result += "(no save data found)\n";
  }

  return {result, false};
}

}  // namespace tools
