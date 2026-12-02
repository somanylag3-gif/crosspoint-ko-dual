#pragma once

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>

constexpr int O_RDONLY = 0;
constexpr int O_RDWR = 1;
constexpr int O_CREAT = 2;
inline size_t testWriteLimit = std::numeric_limits<size_t>::max();
inline bool testStorageOffline = false;
inline std::filesystem::path testSdRoot;
inline size_t testProgressExists = 0;
inline size_t testIndexSeeks = 0;
inline size_t testIndexReads = 0;
inline bool testFailNameRead = false;
inline bool testFailDirectoryRead = false;

class HalFile {
  std::filesystem::path path;
  std::fstream stream;
  std::filesystem::directory_iterator cursor;
  bool directory = false;
  bool valid = false;
  bool ioError = false;

 public:
  HalFile() = default;
  HalFile(HalFile&&) = default;
  HalFile& operator=(HalFile&&) = default;
  HalFile(const std::filesystem::path& p, int flags = O_RDONLY) : path(p) {
    if (testStorageOffline) return;
    directory = std::filesystem::is_directory(p);
    if (directory) {
      cursor = std::filesystem::directory_iterator(p);
      valid = true;
      return;
    }
    if ((flags & O_CREAT) && !std::filesystem::exists(p)) {
      std::ofstream create(p, std::ios::binary);
    }
    stream.open(p, std::ios::binary | std::ios::in | ((flags & O_RDWR) ? std::ios::out : std::ios::openmode{}));
    valid = stream.is_open();
  }
  explicit operator bool() const { return valid && !testStorageOffline; }
  bool isDirectory() const { return directory; }
  size_t size() { return directory ? 0 : std::filesystem::file_size(path); }
  size_t getName(char* out, size_t count) {
    if (testFailNameRead) return 0;
    const auto name = path.filename().string();
    std::snprintf(out, count, "%s", name.c_str());
    return name.size();
  }
  HalFile openNextFile() {
    if (testFailDirectoryRead) {
      ioError = true;
      return {};
    }
    if (cursor == std::filesystem::directory_iterator{}) return {};
    const auto next = cursor->path();
    ++cursor;
    return HalFile(next);
  }
  bool hasError() const { return ioError || !valid; }
  bool seek(size_t pos) {
    if (path.filename() == "cards.idx") ++testIndexSeeks;
    if (!*this) return false;
    stream.clear();
    stream.seekg(pos);
    stream.seekp(pos);
    return bool(stream);
  }
  int read(void* out, size_t size) {
    if (path.filename() == "cards.idx") ++testIndexReads;
    if (!*this) return -1;
    stream.read(static_cast<char*>(out), size);
    return static_cast<int>(stream.gcount());
  }
  size_t write(const void* data, size_t size) {
    if (!*this) return 0;
    size = std::min(size, testWriteLimit);
    stream.write(static_cast<const char*>(data), size);
    return stream ? size : 0;
  }
  void flush() { stream.flush(); }
  bool close() {
    stream.close();
    valid = false;
    return !stream.fail();
  }
};
class TestStorage {
 public:
  HalFile open(const char* path, int flags = O_RDONLY) {
    return HalFile(testSdRoot / (path[0] == '/' ? path + 1 : path), flags);
  }
  bool exists(const char* path) {
    if (std::strstr(path, "/Anki/progress/") && std::strlen(path) >= 4 &&
        std::strcmp(path + std::strlen(path) - 4, ".bin") == 0)
      ++testProgressExists;
    return !testStorageOffline && std::filesystem::exists(testSdRoot / (path[0] == '/' ? path + 1 : path));
  }
  bool remove(const char* path) {
    if (testStorageOffline) return false;
    return std::filesystem::remove(testSdRoot / (path[0] == '/' ? path + 1 : path));
  }
  bool rename(const char* from, const char* to) {
    if (testStorageOffline) return false;
    std::filesystem::rename(testSdRoot / (from[0] == '/' ? from + 1 : from), testSdRoot / (to[0] == '/' ? to + 1 : to));
    return true;
  }
  bool ensureDirectoryExists(const char* path) {
    if (testStorageOffline) return false;
    const auto dest = testSdRoot / (path[0] == '/' ? path + 1 : path);
    std::filesystem::create_directories(dest);
    return std::filesystem::is_directory(dest);
  }
};
inline TestStorage testStorage;
#define Storage testStorage
