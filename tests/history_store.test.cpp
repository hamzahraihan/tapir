#include <doctest.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincrypt.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "clipboard.h"
#include "config.h"
#include "history_codec.h"
#include "util/config_path.h"
#include "util/history_store.h"

// `history_store` is the only module that touches DPAPI and the history file,
// so this file owns both its fixtures and its fault injection. Everything is
// redirected through TAPIR_CONFIG_DIR (read on every util::config::* call), so
// no src/ seam is needed and a developer's real history is never touched.
namespace tapir::test {
namespace {

class EnvVar {
 public:
  EnvVar(const wchar_t* name, const std::wstring& value) : name_(name) {
    const DWORD size = ::GetEnvironmentVariableW(name_, nullptr, 0);
    if (size > 0) {
      previous_.resize(size);
      ::GetEnvironmentVariableW(name_, previous_.data(), size);
      previous_.resize(size - 1);
    }
    ::SetEnvironmentVariableW(name_, value.c_str());
  }

  EnvVar(const EnvVar&) = delete;
  EnvVar& operator=(const EnvVar&) = delete;

  ~EnvVar() {
    ::SetEnvironmentVariableW(name_, previous_.empty() ? nullptr : previous_.c_str());
  }

 private:
  const wchar_t* name_;
  std::wstring previous_;
};

std::wstring EnvironmentValue(const wchar_t* name) {
  const DWORD size = ::GetEnvironmentVariableW(name, nullptr, 0);
  if (size == 0) return {};
  std::wstring value(size, L'\0');
  ::GetEnvironmentVariableW(name, value.data(), size);
  value.resize(size - 1);
  return value;
}

std::wstring UniqueDirectory() {
  static int counter = 0;
  ++counter;
  return (std::filesystem::temp_directory_path() /
          (L"tapir-history-store-" + std::to_wstring(::GetCurrentProcessId()) + L"-" +
           std::to_wstring(counter)))
      .wstring();
}

// A unique config directory plus the TAPIR_CONFIG_DIR override, both undone in
// reverse order on scope exit. Process-global, so the suite stays serial
// (doctest's default).
class ConfigDir {
 public:
  ConfigDir() : path_(UniqueDirectory()) {
    std::error_code error;
    std::filesystem::create_directories(path_, error);
  }

  ConfigDir(const ConfigDir&) = delete;
  ConfigDir& operator=(const ConfigDir&) = delete;

  ~ConfigDir() {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }

  const std::wstring& path() const noexcept { return path_; }

  std::wstring File(const wchar_t* leaf) const {
    return (std::filesystem::path(path_) / leaf).wstring();
  }

 private:
  std::wstring path_;
};

bool Exists(const std::wstring& path) {
  std::error_code error;
  return std::filesystem::exists(path, error);
}

bool IsDirectory(const std::wstring& path) {
  std::error_code error;
  return std::filesystem::is_directory(path, error);
}

void RemoveAll(const std::wstring& path) {
  std::error_code error;
  std::filesystem::remove_all(path, error);
}

std::string ReadFile(const std::wstring& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return {};
  return std::string(std::istreambuf_iterator<char>(input),
                     std::istreambuf_iterator<char>());
}

void WriteFile(const std::wstring& path, std::string_view bytes) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

void RequireWriteFile(const std::wstring& path, std::string_view bytes) {
  WriteFile(path, bytes);
  REQUIRE_MESSAGE(Exists(path), "fixture file could not be written");
}

std::string Log() { return ReadFile(tapir::util::config::logPath()); }

bool LogContains(std::string_view needle) {
  return Log().find(needle) != std::string::npos;
}

std::size_t CountOccurrences(std::string_view haystack, std::string_view needle) {
  if (needle.empty()) return 0;
  std::size_t count = 0;
  for (std::size_t at = haystack.find(needle); at != std::string_view::npos;
       at = haystack.find(needle, at + needle.size())) {
    ++count;
  }
  return count;
}

// UTF-16LE bytes of `text`, without a terminator, as `history_codec` writes
// them. Used to prove the encrypted body does not carry the plaintext.
std::string Utf16Bytes(std::wstring_view text) {
  std::string bytes;
  bytes.reserve(text.size() * 2);
  for (const wchar_t unit : text) {
    const auto value = static_cast<std::uint16_t>(unit);
    bytes.push_back(static_cast<char>(value & 0xFFu));
    bytes.push_back(static_cast<char>((value >> 8) & 0xFFu));
  }
  return bytes;
}

// One DPAPI round-trip, probed once per process. A hosted CI container or a
// session with no loaded profile can refuse CryptProtectData; the encrypted
// cases then self-gate instead of failing the build.
bool DpapiUsable() {
  static const bool usable = [] {
    const char sample = 'x';
    DATA_BLOB input{1, reinterpret_cast<BYTE*>(const_cast<char*>(&sample))};
    DATA_BLOB protected_blob{};
    if (::CryptProtectData(&input, nullptr, nullptr, nullptr, nullptr, 0,
                           &protected_blob) == FALSE) {
      return false;
    }
    DATA_BLOB plain{};
    const bool ok =
        ::CryptUnprotectData(&protected_blob, nullptr, nullptr, nullptr, nullptr, 0,
                             &plain) != FALSE;
    if (ok && plain.pbData != nullptr) ::LocalFree(plain.pbData);
    if (protected_blob.pbData != nullptr) ::LocalFree(protected_blob.pbData);
    return ok;
  }();
  return usable;
}

// This vendored doctest (2.5.3) has no runtime DOCTEST_SKIP macro, so a skip is
// an explicit message plus an early return: the case reports as passed and the
// note appears in the output next to it.
#define SKIP_WITHOUT_DPAPI()                                                       \
  if (!tapir::test::DpapiUsable()) {                                               \
    MESSAGE("skip: DPAPI unavailable in this session (CryptProtectData refused)"); \
    return;                                                                        \
  }

}  // namespace
}  // namespace tapir::test

using tapir::history::EncodePrefix;
using tapir::history::Records;

// Group A: Load. No DPAPI involved.
TEST_CASE("history store: a missing history file loads as empty history") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());

  CHECK(tapir::history_store::Load().empty());
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat.bak")));
  // No file and no backup is the normal first-run state, so nothing is logged.
  CHECK_FALSE(tapir::test::LogContains("history"));
}

TEST_CASE("history store: a truncated prefix is backed up and loads empty") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  const std::string truncated = "TPRH";  // 4 bytes, kPrefixSize is 8
  tapir::test::RequireWriteFile(config.File(L"history.dat"), truncated);

  CHECK(tapir::history_store::Load().empty());
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat")));
  CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat.bak")), truncated);
  CHECK(tapir::test::LogContains("history truncated prefix; backed up"));
}

TEST_CASE("history store: an empty history file is backed up and loads empty") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  tapir::test::RequireWriteFile(config.File(L"history.dat"), "");

  CHECK(tapir::history_store::Load().empty());
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat")));
  CHECK(tapir::test::Exists(config.File(L"history.dat.bak")));
  CHECK(tapir::test::LogContains("truncated prefix; backed up"));
}

TEST_CASE("history store: a bad magic byte is backed up and loads empty") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  std::string bytes = tapir::history::EncodePrefix(false);
  bytes[0] = 'X';
  tapir::test::RequireWriteFile(config.File(L"history.dat"), bytes);

  CHECK(tapir::history_store::Load().empty());
  CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat.bak")), bytes);
  CHECK(tapir::test::LogContains("invalid prefix; backed up"));
}

TEST_CASE("history store: a wrong version or non-zero reserved byte is rejected") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());

  for (const std::size_t index : {std::size_t{4}, std::size_t{6}, std::size_t{7}}) {
    tapir::test::RemoveAll(config.path());
    std::error_code error;
    std::filesystem::create_directories(config.path(), error);
    std::string bytes = tapir::history::EncodePrefix(false);
    bytes[index] = 2;
    tapir::test::RequireWriteFile(config.File(L"history.dat"), bytes);

    CHECK(tapir::history_store::Load().empty());
    CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat.bak")), bytes);
    CHECK(tapir::test::LogContains("invalid prefix; backed up"));
  }
}

TEST_CASE("history store: a payload shorter than its record count is backed up") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  // Count says two records, but no record bytes follow.
  std::string bytes = tapir::history::EncodePrefix(false);
  bytes += std::string("\x02\x00\x00\x00", 4);
  tapir::test::RequireWriteFile(config.File(L"history.dat"), bytes);

  CHECK(tapir::history_store::Load().empty());
  CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat.bak")), bytes);
  CHECK(tapir::test::LogContains("corrupt payload; backed up"));
}

TEST_CASE("history store: one trailing byte makes the payload corrupt") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  std::string bytes = tapir::history::EncodePrefix(false);
  bytes += tapir::history::EncodePayload({{L"hello", 42, false}});
  bytes.push_back('\x7f');  // DecodePayload requires an exact length
  tapir::test::RequireWriteFile(config.File(L"history.dat"), bytes);

  CHECK(tapir::history_store::Load().empty());
  CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat.bak")), bytes);
  CHECK(tapir::test::LogContains("corrupt payload; backed up"));
}

TEST_CASE("history store: a truncated file is recovered from over a garbage backup") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());

  // A backup left over from an earlier crash: it must never be read, only
  // replaced.
  tapir::test::RequireWriteFile(config.File(L"history.dat.bak"), "\xff\xfe garbage");

  const std::string first = "TPR";             // truncated
  const std::string second = "not even close";  // bad magic
  tapir::test::RequireWriteFile(config.File(L"history.dat"), first);
  CHECK(tapir::history_store::Load().empty());
  // The stale garbage backup has been replaced by the truncated original.
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat")));
  CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat.bak")), first);

  tapir::test::RequireWriteFile(config.File(L"history.dat"), second);
  CHECK(tapir::history_store::Load().empty());

  CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat.bak")), second);
  const std::string log = tapir::test::Log();
  CHECK_EQ(tapir::test::CountOccurrences(log, "backed up"), 2u);
}

TEST_CASE("history store: a stale history.dat.tmp is ignored and left alone") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());

  const Records records{{L"kept", 7, true}};
  std::string bytes = tapir::history::EncodePrefix(false);
  bytes += tapir::history::EncodePayload(records);
  tapir::test::RequireWriteFile(config.File(L"history.dat"), bytes);
  const std::string stale = "stale temporary bytes";
  tapir::test::RequireWriteFile(config.File(L"history.dat.tmp"), stale);

  const Records loaded = tapir::history_store::Load();
  REQUIRE_EQ(loaded.size(), 1u);
  CHECK_EQ(loaded[0].text, L"kept");
  CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat.tmp")), stale);
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat.bak")));
}

TEST_CASE("history store: a history.dat directory takes the read-failure branch") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  std::error_code error;
  std::filesystem::create_directory(config.File(L"history.dat"), error);
  REQUIRE_FALSE(error);

  CHECK(tapir::history_store::Load().empty());
  CHECK(tapir::test::LogContains("read failed; backed up"));
  // BackUpAndLog ignores the move result: the directory is moved aside as the
  // backup, and the log still claims a backup happened either way.
  CHECK(tapir::test::IsDirectory(config.File(L"history.dat.bak")));
}

TEST_CASE("history store: no log line ever contains clipboard text") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  // A corrupt payload that still carries the literal text, as the privacy
  // audit claims: the log records a reason only, never the payload.
  std::string bytes = tapir::history::EncodePrefix(false);
  bytes += std::string("\x01\x00\x00\x00", 4);  // count 1
  bytes += std::string("\x07\x00\x00\x00", 4);  // length 7, but only 6 follow
  bytes += std::string(8, '\0');                // FILETIME
  bytes += '\0';                                // not pinned
  bytes += tapir::test::Utf16Bytes(L"SECRET");
  tapir::test::RequireWriteFile(config.File(L"history.dat"), bytes);

  CHECK(tapir::history_store::Load().empty());  // corrupt: length does not add up
  const std::string log = tapir::test::Log();
  CHECK_FALSE(log.empty());
  CHECK(log.find("SECRET") == std::string::npos);
  CHECK(log.find("corrupt payload; backed up") != std::string::npos);
}

TEST_CASE("history store: a config folder that does not exist loads empty") {
  const std::wstring missing =
      (std::filesystem::temp_directory_path() /
       (L"tapir-history-store-missing-" + std::to_wstring(::GetCurrentProcessId())))
          .wstring();
  tapir::test::RemoveAll(missing);
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", missing);

  CHECK(tapir::history_store::Load().empty());
  // A fresh install takes the "read failed" branch (ERROR_PATH_NOT_FOUND is not
  // ERROR_FILE_NOT_FOUND), and the log write silently no-ops because the folder
  // is missing. Nothing is created as a side effect of a read.
  CHECK_FALSE(tapir::test::Exists(missing));
}

// Group B: Save, no DPAPI involved.
TEST_CASE("history store: encrypt_history=false saves an unencrypted, readable payload") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());

  // The documented opt-out key, `[privacy] encrypt_history = false`, routes a
  // plain payload through Save: no DPAPI, and the payload stays inspectable.
  const auto parsed = tapir::config::parse("[privacy]\nencrypt_history = false\n");
  REQUIRE(parsed.valid);
  CHECK_FALSE(parsed.settings.privacy.encryptHistory);

  const Records records{{L"plain text", 123, true}, {L"another", 456, false}};
  REQUIRE(tapir::history_store::Save(parsed.settings.privacy.encryptHistory, records));

  const std::string bytes = tapir::test::ReadFile(config.File(L"history.dat"));
  REQUIRE_GT(bytes.size(), tapir::history::kPrefixSize);
  CHECK_EQ(bytes.substr(0, tapir::history::kPrefixSize), EncodePrefix(false));
  CHECK_EQ(static_cast<unsigned char>(bytes[5]), 0u);  // encrypted flag clear
  CHECK_EQ(bytes.substr(tapir::history::kPrefixSize), tapir::history::EncodePayload(records));
  CHECK(bytes.find(tapir::test::Utf16Bytes(L"plain text")) != std::string::npos);
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat.tmp")));

  const Records loaded = tapir::history_store::Load();
  REQUIRE_EQ(loaded.size(), records.size());
  CHECK_EQ(loaded[0].text, L"plain text");
  CHECK(loaded[0].pinned);
}

TEST_CASE("history store: a plain save round-trips text, FILETIME and pin") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  const Records records{
      {L"newest", 0x01DCA2B3C4D5E6F7ull, false},
      {L"pinned caf\x00e9", 0x0100000000000001ull, true},
  };

  REQUIRE(tapir::history_store::Save(false, records));
  CHECK(tapir::test::Exists(config.File(L"history.dat")));
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat.tmp")));
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat.bak")));

  const Records loaded = tapir::history_store::Load();
  REQUIRE_EQ(loaded.size(), 2u);
  CHECK_EQ(loaded[0].text, L"newest");
  CHECK_EQ(loaded[0].filetime, 0x01DCA2B3C4D5E6F7ull);
  CHECK_FALSE(loaded[0].pinned);
  CHECK_EQ(loaded[1].text, L"pinned caf\x00e9");
  CHECK_EQ(loaded[1].filetime, 0x0100000000000001ull);
  CHECK(loaded[1].pinned);
}

TEST_CASE("history store: saving twice replaces the file without a backup") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());

  REQUIRE(tapir::history_store::Save(false, {{L"first", 1, false}}));
  REQUIRE(tapir::history_store::Save(false, {{L"second", 2, false}}));

  const Records loaded = tapir::history_store::Load();
  REQUIRE_EQ(loaded.size(), 1u);
  CHECK_EQ(loaded[0].text, L"second");
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat.bak")));
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat.tmp")));
}

TEST_CASE("history store: a failed replace leaves the old file and no temp file") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  REQUIRE(tapir::history_store::Save(false, {{L"original", 1, false}}));
  const std::string before = tapir::test::ReadFile(config.File(L"history.dat"));
  REQUIRE_FALSE(before.empty());

  // Another process reading history keeps history.dat open with FILE_SHARE_READ,
  // so the atomic replace cannot take it. This is the branch that proves Save
  // publishes through history.dat.tmp: writing in place would fail earlier, in
  // WriteAll, and log "write failed" instead.
  HANDLE holder = ::CreateFileW(config.File(L"history.dat").c_str(), GENERIC_READ,
                                FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
  REQUIRE_MESSAGE(holder != INVALID_HANDLE_VALUE, "could not open history.dat to hold it");
  const bool saved = tapir::history_store::Save(false, {{L"blocked", 2, false}});
  ::CloseHandle(holder);

  CHECK_FALSE(saved);
  CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat")), before);
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat.tmp")));
  CHECK(tapir::test::LogContains("history replace failed; not saved"));
  CHECK_FALSE(tapir::test::LogContains("history write failed; not saved"));
}

TEST_CASE("history store: replacing an open file uses rename, not a copy") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  REQUIRE(tapir::history_store::Save(false, {{L"original", 1, false}}));
  const std::string before = tapir::test::ReadFile(config.File(L"history.dat"));
  REQUIRE_FALSE(before.empty());

  // Share read and write, but not delete: a plain copy over history.dat could
  // open it for writing, while replacing it by rename requires FILE_SHARE_DELETE
  // on the handle already holding it. No concurrent writes are needed.
  HANDLE holder = ::CreateFileW(config.File(L"history.dat").c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  REQUIRE_MESSAGE(holder != INVALID_HANDLE_VALUE, "could not open history.dat to hold it");
  const bool saved = tapir::history_store::Save(false, {{L"blocked", 2, false}});
  ::CloseHandle(holder);

  CHECK_FALSE(saved);
  CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat")), before);
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat.tmp")));
}

TEST_CASE("history store: a failed temp write leaves the file untouched") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  REQUIRE(tapir::history_store::Save(false, {{L"original", 1, false}}));
  const std::string before = tapir::test::ReadFile(config.File(L"history.dat"));
  // A directory where the temp file should go: CreateFileW(CREATE_ALWAYS) fails.
  std::error_code error;
  std::filesystem::create_directory(config.File(L"history.dat.tmp"), error);
  REQUIRE_FALSE(error);

  CHECK_FALSE(tapir::history_store::Save(false, {{L"blocked", 2, false}}));
  CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat")), before);
  CHECK(tapir::test::LogContains("history write failed; not saved"));
}

TEST_CASE("history store: a deleted config folder is recreated by Save") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  tapir::test::RequireWriteFile(config.File(L"unrelated.txt"), "x");
  tapir::test::RemoveAll(config.path());
  REQUIRE_FALSE(tapir::test::Exists(config.path()));

  REQUIRE(tapir::history_store::Save(false, {{L"restored", 5, false}}));
  CHECK(tapir::test::Exists(config.path()));
  const Records loaded = tapir::history_store::Load();
  REQUIRE_EQ(loaded.size(), 1u);
  CHECK_EQ(loaded[0].text, L"restored");
}

TEST_CASE("history store: a one megabyte entry round-trips byte exactly") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  // 1 MB of text is the clipboard entry cap, not a store cap: the store must
  // pass it through unchanged.
  std::wstring text(1024 * 512, L'x');
  text[0] = L'A';
  text.back() = L'Z';
  REQUIRE_EQ(text.size() * sizeof(wchar_t), std::size_t{1024 * 1024});

  REQUIRE(tapir::history_store::Save(false, {{text, 99, true}}));
  const Records loaded = tapir::history_store::Load();
  REQUIRE_EQ(loaded.size(), 1u);
  CHECK_EQ(loaded[0].text.size(), text.size());
  CHECK_EQ(loaded[0].text[0], L'A');
  CHECK_EQ(loaded[0].text.back(), L'Z');
  CHECK(loaded[0].text == text);
  CHECK_EQ(loaded[0].filetime, 99u);
  CHECK(loaded[0].pinned);
}

TEST_CASE("history store: six hundred entries keep their order") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  // More than the default 500-entry clipboard cap, so this also locks in that
  // capping is not pushed down into the store.
  Records records;
  records.reserve(600);
  for (int i = 0; i < 600; ++i) {
    records.push_back({L"entry " + std::to_wstring(i), static_cast<std::uint64_t>(i),
                       i % 7 == 0});
  }

  REQUIRE(tapir::history_store::Save(false, records));
  const Records loaded = tapir::history_store::Load();
  REQUIRE_EQ(loaded.size(), records.size());
  for (std::size_t i = 0; i < records.size(); ++i) {
    CHECK_EQ(loaded[i].text, records[i].text);
    CHECK_EQ(loaded[i].filetime, records[i].filetime);
    CHECK_EQ(loaded[i].pinned, records[i].pinned);
  }
}

// Group C: DPAPI. Every case self-gates on the probe above.
TEST_CASE("history store: an encrypted save does not store the plaintext") {
  SKIP_WITHOUT_DPAPI();
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  const std::wstring secret = L"a secret worth protecting";
  const Records records{{secret, 11, false}};
  const std::string plaintext = EncodePayload(records);

  REQUIRE(tapir::history_store::Save(true, records));
  const std::string bytes = tapir::test::ReadFile(config.File(L"history.dat"));
  REQUIRE_GT(bytes.size(), tapir::history::kPrefixSize);
  CHECK_EQ(static_cast<unsigned char>(bytes[5]), 1u);  // encrypted flag
  CHECK_EQ(bytes.substr(0, tapir::history::kPrefixSize), EncodePrefix(true));
  // The DPAPI blob carries the payload plus its own header, key material and MAC.
  CHECK_GT(bytes.size(), tapir::history::kPrefixSize + plaintext.size());
  CHECK(bytes.find(tapir::test::Utf16Bytes(secret)) == std::string::npos);

  const Records loaded = tapir::history_store::Load();
  REQUIRE_EQ(loaded.size(), 1u);
  CHECK_EQ(loaded[0].text, secret);
  CHECK_EQ(loaded[0].filetime, 11u);
}

TEST_CASE("history store: a tampered encrypted payload is backed up, not loaded") {
  SKIP_WITHOUT_DPAPI();
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  REQUIRE(tapir::history_store::Save(true, {{L"tamper me", 3, false}}));

  std::string bytes = tapir::test::ReadFile(config.File(L"history.dat"));
  REQUIRE_GT(bytes.size(), tapir::history::kPrefixSize + 2);
  // Flip one bit inside the protected blob; DPAPI's MAC must reject it. No
  // Windows error code is asserted: Microsoft documents it as unstable.
  bytes[tapir::history::kPrefixSize + 1] =
      static_cast<char>(bytes[tapir::history::kPrefixSize + 1] ^ 0x01);
  tapir::test::RequireWriteFile(config.File(L"history.dat"), bytes);

  CHECK(tapir::history_store::Load().empty());
  CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat.bak")), bytes);
  CHECK(tapir::test::LogContains("decryption failed; backed up"));
}

TEST_CASE("history store: an encrypted prefix over junk is backed up") {
  SKIP_WITHOUT_DPAPI();
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  std::string bytes = EncodePrefix(true);
  bytes += std::string(16, '\x5a');
  tapir::test::RequireWriteFile(config.File(L"history.dat"), bytes);

  CHECK(tapir::history_store::Load().empty());
  CHECK_EQ(tapir::test::ReadFile(config.File(L"history.dat.bak")), bytes);
  CHECK(tapir::test::LogContains("decryption failed; backed up"));
}

TEST_CASE("history store: turning encryption off rewrites a plain, readable file") {
  SKIP_WITHOUT_DPAPI();
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  const Records records{{L"toggle", 1234, true}};

  REQUIRE(tapir::history_store::Save(true, records));
  REQUIRE_EQ(static_cast<unsigned char>(
                 tapir::test::ReadFile(config.File(L"history.dat"))[5]),
             1u);
  REQUIRE(tapir::history_store::Save(false, records));

  const std::string bytes = tapir::test::ReadFile(config.File(L"history.dat"));
  CHECK_EQ(static_cast<unsigned char>(bytes[5]), 0u);
  CHECK_EQ(bytes.substr(tapir::history::kPrefixSize), EncodePayload(records));
  const Records loaded = tapir::history_store::Load();
  REQUIRE_EQ(loaded.size(), 1u);
  CHECK_EQ(loaded[0].text, L"toggle");
  CHECK(loaded[0].pinned);
}

TEST_CASE("history store: encryption without DPAPI fails without touching the file") {
  if (tapir::test::DpapiUsable()) {
    MESSAGE("skip: DPAPI works here, so the encryption-failure branch is unreachable");
    return;
  }
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());

  CHECK_FALSE(tapir::history_store::Save(true, {{L"unreachable", 1, false}}));
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat")));
  CHECK_FALSE(tapir::test::Exists(config.File(L"history.dat.tmp")));
  CHECK(tapir::test::LogContains("history encryption failed; not saved"));
}

TEST_CASE("history store: the DPAPI probe agrees with TAPIR_TEST_REQUIRE_DPAPI") {
  // Once one CI run confirms DPAPI works on the runner, set
  // TAPIR_TEST_REQUIRE_DPAPI=1 so a silent loss of the encrypted path fails the
  // build instead of hiding behind the self-gate.
  const bool usable = tapir::test::DpapiUsable();
  if (!usable) {
    MESSAGE("DPAPI unavailable in this session: the encrypted cases self-gated");
  }
  const std::wstring require = tapir::test::EnvironmentValue(L"TAPIR_TEST_REQUIRE_DPAPI");
  if (require == L"1") {
    CHECK_MESSAGE(usable, "TAPIR_TEST_REQUIRE_DPAPI=1 but CryptProtectData refused");
  }
}

// Group D: the clipboard layer above the store: caps and pins survive a reload.
TEST_CASE("history store: the entry cap is applied on load but pinned entries survive") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  tapir::Settings::History limits;
  limits.maxEntries = 3;
  limits.maxEntryBytes = 1 << 20;

  tapir::clipboard::History history(limits);
  history.Push(L"one", 1);
  history.Push(L"two", 2);
  history.Push(L"three", 3);
  REQUIRE(history.SetPinned(2, true));  // "one", the oldest, is pinned
  history.Push(L"four", 4);
  history.Push(L"five", 5);
  history.Push(L"six", 6);
  REQUIRE_EQ(history.Count(), 4u);

  REQUIRE(tapir::history_store::Save(false, history.ToRecords()));
  const Records records = tapir::history_store::Load();
  REQUIRE_EQ(records.size(), 4u);

  tapir::clipboard::History restored(limits);
  restored.Load(records);
  REQUIRE_EQ(restored.Count(), 4u);
  REQUIRE(restored.EntryAt(0) != nullptr);
  REQUIRE(restored.EntryAt(3) != nullptr);
  CHECK_EQ(restored.EntryAt(0)->text, L"six");
  CHECK_EQ(restored.EntryAt(3)->text, L"one");
  CHECK(restored.EntryAt(3)->pinned);
}

TEST_CASE("history store: per-entry byte cap drops oversized unpinned entries, keeps pins") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  tapir::Settings::History limits;
  limits.maxEntries = 500;
  limits.maxEntryBytes = 8;  // eight bytes of UTF-16, i.e. four code units

  // Saving is pass-through; the cap is applied when history is loaded.
  const Records records{
      {L"ok", 1, false},
      {L"unpinned oversized", 2, false},
      {L"pinned oversized", 3, true},
  };
  REQUIRE(tapir::history_store::Save(false, records));
  REQUIRE_EQ(tapir::history_store::Load().size(), records.size());

  tapir::clipboard::History history(limits);
  history.Load(tapir::history_store::Load());
  REQUIRE_EQ(history.Count(), 2u);  // "ok" plus the pinned oversized entry

  bool pinnedKept = false;
  for (std::size_t i = 0; i < history.Count(); ++i) {
    const tapir::clipboard::Entry* entry = history.EntryAt(i);
    REQUIRE(entry != nullptr);
    CHECK(entry->text != L"unpinned oversized");
    if (entry->text == L"pinned oversized") {
      pinnedKept = true;
      CHECK(entry->pinned);
    }
  }
  CHECK(pinnedKept);
}

TEST_CASE("history store: clearing unpinned entries keeps pins after a reload") {
  const tapir::test::ConfigDir config;
  const tapir::test::EnvVar override(L"TAPIR_CONFIG_DIR", config.path());
  tapir::Settings::History limits;
  limits.maxEntries = 500;
  limits.maxEntryBytes = 1 << 20;

  tapir::clipboard::History history(limits);
  history.Push(L"drop me", 1);
  history.Push(L"keep me", 2);
  history.Push(L"drop me too", 3);
  REQUIRE(history.SetPinned(1, true));
  REQUIRE(tapir::history_store::Save(false, history.ToRecords()));

  tapir::clipboard::History cleared(limits);
  cleared.Load(tapir::history_store::Load());
  REQUIRE(cleared.ClearUnpinned());
  REQUIRE_EQ(cleared.Count(), 1u);
  REQUIRE(tapir::history_store::Save(false, cleared.ToRecords()));

  const Records records = tapir::history_store::Load();
  REQUIRE_EQ(records.size(), 1u);
  CHECK_EQ(records[0].text, L"keep me");
  CHECK_EQ(records[0].filetime, 2u);
  CHECK(records[0].pinned);
}
