// Test-only external publication boundary. TXT functions call the REAL Bonjour
// DLL; no network service is actually registered.
#include <winsock2.h>
#include <windows.h>
#include <dns_sd.h>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <new>

namespace {
template<class F> F realTxt(const char* name) {
    // This DLL has a distinct test-only basename, so this cannot load itself.
    static const auto real = LoadLibraryW(L"dnssd.dll");
    const auto function = real ? GetProcAddress(real, name) : nullptr;
    if (!function) std::abort(); // Missing real codec is a fixture failure, not a fake codec.
    return reinterpret_cast<F>(function);
}
}
extern "C" void DNSSD_API TXTRecordCreate(TXTRecordRef* ref, uint16_t size, void* buffer) {
    realTxt<decltype(&TXTRecordCreate)>("TXTRecordCreate")(ref, size, buffer);
}
extern "C" void DNSSD_API TXTRecordDeallocate(TXTRecordRef* ref) {
    realTxt<decltype(&TXTRecordDeallocate)>("TXTRecordDeallocate")(ref);
}
extern "C" DNSServiceErrorType DNSSD_API TXTRecordSetValue(TXTRecordRef* ref, const char* key, uint8_t size, const void* value) {
    return realTxt<decltype(&TXTRecordSetValue)>("TXTRecordSetValue")(ref, key, size, value);
}
extern "C" uint16_t DNSSD_API TXTRecordGetLength(const TXTRecordRef* ref) {
    return realTxt<decltype(&TXTRecordGetLength)>("TXTRecordGetLength")(ref);
}
extern "C" const void* DNSSD_API TXTRecordGetBytesPtr(const TXTRecordRef* ref) {
    return realTxt<decltype(&TXTRecordGetBytesPtr)>("TXTRecordGetBytesPtr")(ref);
}

struct _DNSServiceRef_t { unsigned marker = 0x415054; };
extern "C" DNSServiceErrorType DNSSD_API DNSServiceRegister(
    DNSServiceRef* ref, DNSServiceFlags, uint32_t, const char* name,
    const char* type, const char*, const char*, uint16_t port, uint16_t length,
    const void* txt, DNSServiceRegisterReply callback, void* context) {
    const auto* file = _wgetenv(L"NEARCAST_TEST_DNSSD_RECORD_FILE");
    if (!file || !ref || !name || !type || !callback || !txt) return kDNSServiceErr_BadParam;
    try {
        std::ofstream out(std::filesystem::path(file), std::ios::app | std::ios::binary);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out << type << '\t' << name << '\t' << ntohs(port) << '\t';
        constexpr char hex[] = "0123456789abcdef";
        const auto* bytes = static_cast<const unsigned char*>(txt);
        for (unsigned i = 0; i < length; ++i) out << hex[bytes[i] >> 4] << hex[bytes[i] & 15];
        out << '\n'; out.flush();
        *ref = new _DNSServiceRef_t;
        callback(*ref, 0, kDNSServiceErr_NoError, name, type, "local.", context);
        return kDNSServiceErr_NoError;
    } catch (...) { return kDNSServiceErr_Unknown; }
}
extern "C" void DNSSD_API DNSServiceRefDeallocate(DNSServiceRef ref) { delete ref; }
