#include <windows.h>
#include <iostream>

// Inspect the final EXE without starting it, initializing providers or touching
// any identity. This catches a CRT bridge accidentally linked only into probes.
int wmain(int argc, wchar_t** argv)
{
    if (argc != 2) return 2;
    const HMODULE image = LoadLibraryExW(argv[1], nullptr, DONT_RESOLVE_DLL_REFERENCES);
    if (!image) return 3;
    const bool present = GetProcAddress(image, "OPENSSL_Applink") != nullptr;
    FreeLibrary(image);
    if (!present) std::cerr << "Final NearCast EXE lacks OPENSSL_Applink\n";
    return present ? 0 : 1;
}
