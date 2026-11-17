#pragma once
#include <windows.h>
#include <algorithm>
#include <string>

namespace nearcast::ui {
// A small premultiplied ARGB surface for desktop chrome. GDI draws grayscale
// coverage into a separate mask, so panel opacity never dims credential text.
class ChromeMaterialSurface {
public:
    ChromeMaterialSurface(HDC reference,int width,int height):width_(width),height_(height){
        BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=width;info.bmiHeader.biHeight=-height;
        info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        dc_=CreateCompatibleDC(reference);maskDc_=CreateCompatibleDC(reference);
        bitmap_=CreateDIBSection(reference,&info,DIB_RGB_COLORS,reinterpret_cast<void**>(&pixels_),nullptr,0);
        maskBitmap_=CreateDIBSection(reference,&info,DIB_RGB_COLORS,reinterpret_cast<void**>(&mask_),nullptr,0);
        if(!Valid())return;
        previous_=SelectObject(dc_,bitmap_);previousMask_=SelectObject(maskDc_,maskBitmap_);
        std::fill_n(pixels_,Count(),DWORD(0));SetBkMode(maskDc_,TRANSPARENT);SetTextColor(maskDc_,RGB(255,255,255));
    }
    ~ChromeMaterialSurface(){
        if(previous_)SelectObject(dc_,previous_);if(previousMask_)SelectObject(maskDc_,previousMask_);
        if(bitmap_)DeleteObject(bitmap_);if(maskBitmap_)DeleteObject(maskBitmap_);
        if(dc_)DeleteDC(dc_);if(maskDc_)DeleteDC(maskDc_);
    }
    ChromeMaterialSurface(const ChromeMaterialSurface&)=delete;
    ChromeMaterialSurface& operator=(const ChromeMaterialSurface&)=delete;
    bool Valid() const{return dc_&&maskDc_&&bitmap_&&maskBitmap_&&pixels_&&mask_&&width_>0&&height_>0;}
    void Region(HRGN region,COLORREF color,BYTE alpha,int stroke=0){
        ClearMask();const auto white=static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
        if(stroke)FrameRgn(maskDc_,region,white,stroke,stroke);else FillRgn(maskDc_,region,white);
        Composite(color,alpha);
    }
    void Text(const std::wstring& value,RECT rect,int size,COLORREF color,const wchar_t* face,int weight,int spacing=0){
        ClearMask();const auto font=CreateFontW(-size,0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,face);
        if(!font)return;
        const auto previous=SelectObject(maskDc_,font);SetTextCharacterExtra(maskDc_,spacing);
        DrawTextW(maskDc_,value.c_str(),static_cast<int>(value.size()),&rect,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
        SetTextCharacterExtra(maskDc_,0);SelectObject(maskDc_,previous);DeleteObject(font);Composite(color,255);
    }
    bool Present(HWND window){
        const auto screen=GetDC(nullptr);SIZE size{width_,height_};POINT origin{};
        BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
        const bool result=UpdateLayeredWindow(window,screen,nullptr,&size,dc_,&origin,0,&blend,ULW_ALPHA)!=FALSE;
        if(screen)ReleaseDC(nullptr,screen);return result;
    }
private:
    std::size_t Count()const{return std::size_t(width_)*std::size_t(height_);}
    void ClearMask(){std::fill_n(mask_,Count(),DWORD(0));}
    void Composite(COLORREF color,BYTE opacity){
        GdiFlush(); // Finish GDI writes before reading the DIB coverage bytes.
        for(std::size_t i=0;i<Count();++i){
            const unsigned alpha=((mask_[i]&255U)*opacity+127U)/255U;if(!alpha)continue;
            const unsigned inverse=255U-alpha,destination=pixels_[i];
            const auto channel=[&](unsigned source,unsigned shift){return (source*alpha+((destination>>shift)&255U)*inverse+127U)/255U;};
            const unsigned outAlpha=alpha+(((destination>>24)*inverse+127U)/255U);
            pixels_[i]=(outAlpha<<24)|(channel(GetRValue(color),16)<<16)|(channel(GetGValue(color),8)<<8)|channel(GetBValue(color),0);
        }
    }
    int width_,height_;
    HDC dc_=nullptr,maskDc_=nullptr;
    HBITMAP bitmap_=nullptr,maskBitmap_=nullptr;
    HGDIOBJ previous_=nullptr,previousMask_=nullptr;
    DWORD* pixels_=nullptr;DWORD* mask_=nullptr;
};
}
