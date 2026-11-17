#pragma once
#include <windows.h>
#include <string>

namespace nearcast::test {
inline HWND PresentationControlsWindow(HWND owner){
    struct Search {HWND owner,result=nullptr;} search{owner};
    EnumThreadWindows(GetWindowThreadProcessId(owner,nullptr),+[](HWND candidate,LPARAM value)->BOOL{
        auto& search=*reinterpret_cast<Search*>(value);wchar_t title[96]{};GetWindowTextW(candidate,title,96);
        if(GetWindow(candidate,GW_OWNER)==search.owner&&std::wstring(title)==L"NearHub Cast presentation controls"){
            search.result=candidate;return FALSE;
        }
        return TRUE;
    },reinterpret_cast<LPARAM>(&search));
    return search.result;
}
}
