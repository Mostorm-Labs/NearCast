#include "WindowIconTheme.h"
#include <iostream>
#include <stdexcept>
#include <vector>
void check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
std::vector<DWORD> draw(HICON icon,int size,DWORD background){
    BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=size;info.bmiHeader.biHeight=-size;
    info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    void* bits=nullptr;const auto dc=CreateCompatibleDC(nullptr);const auto bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0);
    check(dc&&bitmap&&bits,"offscreen icon render surface");const auto previous=SelectObject(dc,bitmap);
    std::fill_n(static_cast<DWORD*>(bits),size*size,background);
    check(DrawIconEx(dc,0,0,icon,size,size,0,nullptr,DI_NORMAL)!=FALSE,"render original embedded application icon");GdiFlush();
    std::vector<DWORD> pixels(static_cast<DWORD*>(bits),static_cast<DWORD*>(bits)+size*size);
    SelectObject(dc,previous);DeleteObject(bitmap);DeleteDC(dc);return pixels;
}
int wmain(int argc,wchar_t** argv){try{
    const auto fixtureInstance=GetModuleHandleW(nullptr);
    const auto instance=argc>1?LoadLibraryExW(argv[1],nullptr,LOAD_LIBRARY_AS_DATAFILE|LOAD_LIBRARY_AS_IMAGE_RESOURCE):fixtureInstance;
    check(instance!=nullptr,"open icon resources without executing the application");
    for(const int size:{16,20,24,32,40,48,64,96,128,256})for(const DWORD background:{0xfff3f3f3U,0xff121212U}){
        std::vector<DWORD> original;
        for(const int id:{IDI_NEARCAST_APP,IDI_NEARCAST_TASKBAR_LIGHT,IDI_NEARCAST_TASKBAR_DARK}){
            const auto icon=static_cast<HICON>(LoadImageW(instance,MAKEINTRESOURCEW(id),IMAGE_ICON,size,size,argc>1?0:LR_SHARED));check(icon!=nullptr,"each resource contains small and high DPI icons");
            const auto pixels=draw(icon,size,background);unsigned white=0,navy=0;
            for(const auto pixel:pixels){const auto r=(pixel>>16)&255,g=(pixel>>8)&255,b=pixel&255;
                white+=r>225&&g>225&&b>225;navy+=r<80&&g<80&&b<90&&b>=r+5;
            }
            std::cout<<"icon size="<<size<<" id="<<id<<" white="<<white<<" navy="<<navy<<std::endl;
            check(white>=unsigned(size*size/8)&&navy>=unsigned(size*size/4),"Figma white symbol and its opaque navy plate remain visible in both themes");
            // At 16px the rounded SVG edge can partially cover the corner pixel.
            // Check its composited coverage rather than demand a binary edge.
            for(unsigned shift:{0U,8U,16U}){
                const int actual=(pixels.front()>>shift)&255,bg=(background>>shift)&255;
                const int source=shift==0?46:shift==8?33:30;
                check(std::abs(actual-bg)<=std::abs(source-bg)*.12+1,"rounded app corners preserve the taskbar background with fractional edge coverage");
            }
            if(id==IDI_NEARCAST_APP)original=pixels;else check(pixels==original,"theme notifications preserve the same Figma branding without inversion");
            if(argc>1)DestroyIcon(icon);
        }
    }
    const auto window=CreateWindowExW(0,L"STATIC",L"Owned icon resource fixture",WS_OVERLAPPEDWINDOW,0,0,320,240,nullptr,nullptr,fixtureInstance,nullptr);
    check(window!=nullptr,"hidden icon fixture");check(nearcast::ui::ApplyCurrentThemeIcon(window),"apply current theme icon to an actual hidden HWND");
    check(SendMessageW(window,WM_GETICON,ICON_BIG,0)&&SendMessageW(window,WM_GETICON,ICON_SMALL,0),"both window icon sizes are assigned");
    check(GetClassLongPtrW(window,GCLP_HICON)&&GetClassLongPtrW(window,GCLP_HICONSM),"taskbar class icons are assigned");
    DestroyWindow(window);if(argc>1)FreeLibrary(instance);std::cout<<"Application icon resources, DPI and light/dark render checks passed\n";return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
