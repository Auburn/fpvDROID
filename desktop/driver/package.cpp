#include "driver/package.h"

#include <mscat.h>
#include <ncrypt.h>

#include <cstdio>
#include <vector>

#include "driver/devices.h"

namespace kp::desk::driver {

void fail(const std::string &what, DWORD code) { throw DriverError(what + ": " + system_error(code)); }

namespace {

std::vector<uint8_t> read_file(const std::wstring &path) {
  FILE *f = _wfopen(path.c_str(), L"rb");
  if (!f) throw DriverError("cannot read " + utf8(path));
  std::vector<uint8_t> bytes;
  uint8_t part[4096];
  for (size_t n; (n = std::fread(part, 1, sizeof part, f)) > 0;) bytes.insert(bytes.end(), part, part + n);
  std::fclose(f);
  return bytes;
}

void write_file(const std::wstring &path, const void *data, size_t n) {
  FILE *f = _wfopen(path.c_str(), L"wb");
  const bool ok = f && std::fwrite(data, 1, n, f) == n;
  if (f && std::fclose(f) == 0 && ok) return;
  throw DriverError("cannot write " + utf8(path));
}

// What Authenticode wants said in a signature beside the hash (SPC_SP_OPUS_INFO: no name, no address;
// SPC_STATEMENT_TYPE: signed by an individual), in DER as they always read.
uint8_t kOpus[] = {0x30, 0x00};
uint8_t kStatement[] = {0x30, 0x0c, 0x06, 0x0a, 0x2b, 0x06, 0x01, 0x04, 0x01, 0x82, 0x37, 0x02, 0x01, 0x15};
char kOpusOid[] = "1.3.6.1.4.1.311.2.1.12", kStatementOid[] = "1.3.6.1.4.1.311.2.1.11";
char kSha256Oid[] = szOID_NIST_sha256, kSha256RsaOid[] = szOID_RSA_SHA256RSA;

// A private key that is nowhere but in this process: NCrypt keeps a key that is given no name in memory alone.
struct Key {
  NCRYPT_PROV_HANDLE provider = 0;
  NCRYPT_KEY_HANDLE key = 0;
  Key() {
    SECURITY_STATUS rc = NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0);
    if (rc == 0) rc = NCryptCreatePersistedKey(provider, &key, BCRYPT_RSA_ALGORITHM, nullptr, 0, 0);
    DWORD bits = 3072;
    if (rc == 0) rc = NCryptSetProperty(key, NCRYPT_LENGTH_PROPERTY, reinterpret_cast<PBYTE>(&bits), sizeof bits, 0);
    if (rc == 0) rc = NCryptFinalizeKey(key, NCRYPT_SILENT_FLAG);
    if (rc) {
      done();
      fail("no key could be made to sign the driver with", static_cast<DWORD>(rc));
    }
  }
  ~Key() { done(); }
  void done() {
    if (key) NCryptFreeObject(key);
    if (provider) NCryptFreeObject(provider);
    key = provider = 0;
  }
  Key(const Key &) = delete;
  Key &operator=(const Key &) = delete;
};

Certificate make_certificate(const Key &key) {
  const std::wstring text = std::wstring(L"CN=\"") + kSignerName + L"\"";
  uint8_t name[512];
  DWORD name_bytes = sizeof name;
  if (!CertStrToNameW(X509_ASN_ENCODING, text.c_str(), CERT_X500_NAME_STR, nullptr, name, &name_bytes, nullptr))
    fail("the certificate's name", GetLastError());
  CERT_NAME_BLOB subject{name_bytes, name};
  // For signing code, and nothing else: it stands among the PC's trusted roots for a few seconds
  char code_signing[] = szOID_PKIX_KP_CODE_SIGNING;
  LPSTR uses[] = {code_signing};
  CERT_ENHKEY_USAGE usage{1, uses};
  BYTE sign_bit = CERT_DIGITAL_SIGNATURE_KEY_USAGE;
  CRYPT_BIT_BLOB key_usage{1, &sign_bit, 0};
  uint8_t usage_der[64], key_usage_der[16];
  DWORD usage_bytes = sizeof usage_der, key_usage_bytes = sizeof key_usage_der;
  if (!CryptEncodeObject(X509_ASN_ENCODING, X509_ENHANCED_KEY_USAGE, &usage, usage_der, &usage_bytes) ||
      !CryptEncodeObject(X509_ASN_ENCODING, X509_KEY_USAGE, &key_usage, key_usage_der, &key_usage_bytes))
    fail("the certificate's uses", GetLastError());
  char usage_oid[] = szOID_ENHANCED_KEY_USAGE, key_usage_oid[] = szOID_KEY_USAGE;
  CERT_EXTENSION ext[] = {{usage_oid, TRUE, {usage_bytes, usage_der}},
                          {key_usage_oid, TRUE, {key_usage_bytes, key_usage_der}}};
  CERT_EXTENSIONS exts{ARRAYSIZE(ext), ext};
  // From yesterday, in case the clock is put back, for two years: Windows may look at the signature of a package it has
  // in its store again, and the key behind it is long gone.
  FILETIME now;
  GetSystemTimeAsFileTime(&now);
  ULARGE_INTEGER t{{now.dwLowDateTime, now.dwHighDateTime}};
  const ULONGLONG day = 24ull * 3600 * 10000000;
  const auto at = [](ULONGLONG when) {
    const FILETIME f{static_cast<DWORD>(when), static_cast<DWORD>(when >> 32)};
    SYSTEMTIME s;
    FileTimeToSystemTime(&f, &s);
    return s;
  };
  SYSTEMTIME from = at(t.QuadPart - day), to = at(t.QuadPart + 730 * day);
  CRYPT_ALGORITHM_IDENTIFIER algorithm{kSha256RsaOid, {}};
  const PCCERT_CONTEXT c = CertCreateSelfSignCertificate(key.key, &subject, CERT_CREATE_SELFSIGN_NO_KEY_INFO, nullptr,
                                                         &algorithm, &from, &to, &exts);
  if (!c) fail("no certificate could be made to sign the driver with", GetLastError());
  return Certificate(c);
}

struct Message {
  HCRYPTMSG h;
  explicit Message(HCRYPTMSG m) : h(m) {}
  ~Message() {
    if (h) CryptMsgClose(h);
  }
  Message(const Message &) = delete;
  Message &operator=(const Message &) = delete;
  std::vector<uint8_t> get(DWORD what) const {
    DWORD n = 0;
    if (!CryptMsgGetParam(h, what, 0, nullptr, &n)) fail("the catalog", GetLastError());
    std::vector<uint8_t> v(n);
    if (!CryptMsgGetParam(h, what, 0, v.data(), &n)) fail("the catalog", GetLastError());
    v.resize(n);
    return v;
  }
};

void CALLBACK catalog_said(DWORD, DWORD error, LPWSTR line) {
  std::fprintf(stderr, "catalog: error 0x%lx at %ls\n", error, line ? line : L"?");
}

}  // namespace

// What Microsoft's makecat does: a description of the catalog in a file, and the library makes it from that. A catalog
// with SHA-256 hashes is written only by the two functions that are in no header; PowerShell's New-FileCatalog calls
// the same two.
void make_catalog(const std::wstring &folder) {
  using NextMember =
      LPWSTR(WINAPI *)(CRYPTCATCDF *, LPWSTR previous, PFN_CDF_PARSE_ERROR_CALLBACK, CRYPTCATMEMBER **, BOOL, LPVOID);
  using NextAttribute = CRYPTCATATTRIBUTE *(WINAPI *)(CRYPTCATCDF *, LPWSTR member, CRYPTCATMEMBER *,
                                                      CRYPTCATATTRIBUTE * previous, PFN_CDF_PARSE_ERROR_CALLBACK);
  // (nothing of it has been called yet, so it may not be loaded: CMakeLists.txt)
  const HMODULE library = LoadLibraryExW(L"wintrust.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  const auto next_member = reinterpret_cast<NextMember>(
      reinterpret_cast<void *>(GetProcAddress(library, "CryptCATCDFEnumMembersByCDFTagEx")));
  const auto next_attribute = reinterpret_cast<NextAttribute>(
      reinterpret_cast<void *>(GetProcAddress(library, "CryptCATCDFEnumAttributesWithCDFTag")));
  if (!next_member || !next_attribute) throw DriverError("this Windows makes no driver catalogs");

  const std::wstring list = folder + L"\\package.cdf", catalog = folder + L"\\" + kCatalogName;
  const std::string inf = utf8(kInfName);
  const std::string text = "[CatalogHeader]\r\nName=" + utf8(kCatalogName) + "\r\nResultDir=" + utf8(folder) +
                           "\r\nPublicVersion=0x00000001\r\nEncodingType=0x00010001\r\nCatalogVersion=2\r\n"
                           "HashAlgorithms=SHA256\r\nCATATTR1=0x10010001:OSAttr:2:10.0\r\n\r\n"
                           "[CatalogFiles]\r\n<HASH>" +
                           inf + "=" + utf8(folder) + "\\" + inf + "\r\n<HASH>" + inf + "ATTR1=0x10010001:File:" + inf +
                           "\r\n";
  write_file(list, text.data(), text.size());
  DeleteFileW(catalog.c_str());
  std::wstring path = list;
  CRYPTCATCDF *cdf = CryptCATCDFOpen(path.data(), catalog_said);
  if (!cdf) fail("the driver's catalog could not be begun", GetLastError());
  int members = 0;
  for (CRYPTCATATTRIBUTE *a = nullptr; (a = CryptCATCDFEnumCatAttributes(cdf, a, catalog_said));) {
  }
  CRYPTCATMEMBER *member = nullptr;
  for (LPWSTR tag = nullptr; (tag = next_member(cdf, tag, catalog_said, &member, TRUE, nullptr)); members++)
    for (CRYPTCATATTRIBUTE *a = nullptr; (a = next_attribute(cdf, tag, member, a, catalog_said));) {
    }
  const BOOL closed = CryptCATCDFClose(cdf);
  const DWORD error = GetLastError();
  DeleteFileW(list.c_str());
  if (!closed) fail("the driver's catalog could not be written", error);
  if (members != 1) throw DriverError("the driver's catalog came out without the INF in it");
}

// An Authenticode signature: the catalog's list in a PKCS #7 message with one signer. The library's own functions for
// signing files (mssign32.dll) want a key that is stored somewhere; the message functions take one that is not.
Certificate sign_catalog(const std::wstring &catalog) {
  const std::vector<uint8_t> bare = read_file(catalog);
  std::vector<uint8_t> list;
  {
    const Message in(CryptMsgOpenToDecode(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0, 0, 0, nullptr, nullptr));
    if (!in.h || !CryptMsgUpdate(in.h, bare.data(), static_cast<DWORD>(bare.size()), TRUE))
      fail("the driver's catalog could not be read back", GetLastError());
    const std::vector<uint8_t> type = in.get(CMSG_INNER_CONTENT_TYPE_PARAM);
    if (strcmp(reinterpret_cast<const char *>(type.data()), szOID_CTL))
      throw DriverError("the driver's catalog is not one");
    list = in.get(CMSG_CONTENT_PARAM);
  }
  Key key;
  Certificate certificate = make_certificate(key);
  CRYPT_ATTR_BLOB opus{sizeof kOpus, kOpus}, statement{sizeof kStatement, kStatement};
  CRYPT_ATTRIBUTE said[] = {{kOpusOid, 1, &opus}, {kStatementOid, 1, &statement}};
  CMSG_SIGNER_ENCODE_INFO signer{};
  signer.cbSize = sizeof signer;
  signer.pCertInfo = certificate.get()->pCertInfo;
  signer.hNCryptKey = key.key;
  signer.dwKeySpec = CERT_NCRYPT_KEY_SPEC;
  signer.HashAlgorithm.pszObjId = kSha256Oid;
  signer.cAuthAttr = ARRAYSIZE(said);
  signer.rgAuthAttr = said;
  CERT_BLOB with{certificate.get()->cbCertEncoded, certificate.get()->pbCertEncoded};
  CMSG_SIGNED_ENCODE_INFO info{};
  info.cbSize = sizeof info;
  info.cSigners = 1;
  info.rgSigners = &signer;
  info.cCertEncoded = 1;
  info.rgCertEncoded = &with;
  char inner[] = szOID_CTL;
  const Message out(
      CryptMsgOpenToEncode(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0, CMSG_SIGNED, &info, inner, nullptr));
  if (!out.h || !CryptMsgUpdate(out.h, list.data(), static_cast<DWORD>(list.size()), TRUE))
    fail("the driver's catalog could not be signed", GetLastError());
  const std::vector<uint8_t> done = out.get(CMSG_CONTENT_PARAM);
  write_file(catalog, done.data(), done.size());
  return certificate;
}

Certificate make_package(const std::wstring &folder, const std::string &inf_text) {
  write_file(folder + L"\\" + kInfName, inf_text.data(), inf_text.size());
  make_catalog(folder);
  return sign_catalog(folder + L"\\" + kCatalogName);
}

}  // namespace kp::desk::driver
