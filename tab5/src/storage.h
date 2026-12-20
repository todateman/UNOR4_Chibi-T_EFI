// microSD（SD_MMC）。カードはあとから挿しても使える。
#pragma once
#include "app.h"

class SdStorage : public Storage {
public:
  bool ready() override;
  std::vector<std::string> listCsv() override;
  bool read(const std::string& name, std::string& out) override;
  bool write(const std::string& name, const std::string& data) override;
  bool append(const std::string& name, const std::string& data) override;
  bool exists(const std::string& name) override;
private:
  bool mounted_ = false;
};
