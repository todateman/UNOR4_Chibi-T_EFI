#include "storage.h"

#include <SD_MMC.h>
#include <algorithm>

static std::string path(const std::string& n) { return "/" + n; }

bool SdStorage::ready() {
  if (mounted_) {
    File root = SD_MMC.open("/");
    if (root) return true;
    SD_MMC.end();          // 抜かれた
    mounted_ = false;
  }
  mounted_ = SD_MMC.begin("/sdcard", true) && SD_MMC.cardType() != CARD_NONE;
  if (!mounted_) SD_MMC.end();
  return mounted_;
}

std::vector<std::string> SdStorage::listCsv() {
  std::vector<std::string> out;
  File root = SD_MMC.open("/");
  while (File f = root.openNextFile()) {
    std::string name = f.name();
    if (f.isDirectory() || name.empty() || name[0] == '.') continue;   // macOS の "._*" も除く
    std::string up = name;
    for (char& c : up) c = (char)toupper((unsigned char)c);
    if (up.size() < 5 || up.compare(up.size() - 4, 4, ".CSV") != 0) continue;
    if (up.compare(0, 10, "TELEMETRY_") == 0) continue;                // テレメトリの記録は MAP ではない
    out.push_back(name);
    if (out.size() >= 200) break;
  }
  std::sort(out.begin(), out.end());
  return out;
}

bool SdStorage::read(const std::string& name, std::string& out) {
  File f = SD_MMC.open(path(name).c_str());
  if (!f || f.size() > 16384) return false;   // MAP の CSV は 1KB にも満たない
  out.resize(f.size());
  return out.empty() || f.read((uint8_t*)&out[0], out.size()) == out.size();
}

static bool put(const std::string& name, const std::string& d, const char* mode) {
  File f = SD_MMC.open(path(name).c_str(), mode);
  if (!f) return false;
  const bool ok = f.write((const uint8_t*)d.data(), d.size()) == d.size();
  f.close();
  return ok;
}
bool SdStorage::write(const std::string& n, const std::string& d) { return put(n, d, FILE_WRITE); }
bool SdStorage::append(const std::string& n, const std::string& d) { return put(n, d, FILE_APPEND); }
bool SdStorage::exists(const std::string& name) { return SD_MMC.exists(path(name).c_str()); }
