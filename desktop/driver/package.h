// fpvDROID desktop, Windows: the driver package made on the spot: the INF written out, a catalog of it, and the catalog
// signed with a certificate made for this once. Windows installs only a package whose catalog is signed by somebody the
// PC trusts. A certificate that came with the app would have every PC trust whoever got hold of its key; this one's key
// is made in this process's memory, is written nowhere, and is gone before the package is installed.
// Nothing here needs an administrator or changes the PC. Everything throws a DriverError.
#pragma once
#include <stdexcept>
#include <string>

#include <windows.h>

#include <wincrypt.h>

namespace kp::desk::driver {

struct DriverError : std::runtime_error {
  using std::runtime_error::runtime_error;
};
[[noreturn]] void fail(const std::string &what, DWORD code);  // "<what>: <Windows' words for the code>"

inline constexpr wchar_t kInfName[] = L"fpvdroid_winusb.inf";
inline constexpr wchar_t kCatalogName[] = L"fpvdroid_winusb.cat";
inline constexpr wchar_t kSignerName[] = L"fpvDROID adapter set-up (made on this PC)";

// The certificate, without its key.
class Certificate {
public:
  Certificate() = default;
  explicit Certificate(PCCERT_CONTEXT c) : _c(c) {}
  Certificate(Certificate &&o) noexcept : _c(o._c) { o._c = nullptr; }
  Certificate &operator=(Certificate &&o) noexcept {
    std::swap(_c, o._c);
    return *this;
  }
  ~Certificate() {
    if (_c) CertFreeCertificateContext(_c);
  }
  PCCERT_CONTEXT get() const { return _c; }

private:
  PCCERT_CONTEXT _c = nullptr;
};

// Writes the INF and its signed catalog into the folder; returns what they were signed with.
Certificate make_package(const std::wstring &folder, const std::string &inf_text);

// The two steps of it, for the tests.
void make_catalog(const std::wstring &folder);  // unsigned, of the INF in the folder
Certificate sign_catalog(const std::wstring &catalog);

}  // namespace kp::desk::driver
