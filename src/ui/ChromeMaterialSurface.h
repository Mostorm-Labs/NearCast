#pragma once
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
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
        if(previousText_)SelectObject(textDc_,previousText_);
        if(bitmap_)DeleteObject(bitmap_);if(maskBitmap_)DeleteObject(maskBitmap_);
        if(textBitmap_)DeleteObject(textBitmap_);if(textDc_)DeleteDC(textDc_);
        if(dc_)DeleteDC(dc_);if(maskDc_)DeleteDC(maskDc_);
    }
    ChromeMaterialSurface(const ChromeMaterialSurface&)=delete;
    ChromeMaterialSurface& operator=(const ChromeMaterialSurface&)=delete;
    bool Valid() const{return dc_&&maskDc_&&bitmap_&&maskBitmap_&&pixels_&&mask_&&width_>0&&height_>0;}
    const DWORD* ArgbPixels()const{return pixels_;}
    void Path(Gdiplus::GraphicsPath& path,COLORREF color,BYTE alpha,float stroke=0){
        MaskPath(path,stroke);Composite(color,alpha);
    }
    void GradientPath(Gdiplus::GraphicsPath& path,COLORREF color,BYTE top,BYTE bottom){
        MaskPath(path,0);Composite(color,top,bottom);
    }
private:
    void MaskPath(Gdiplus::GraphicsPath& path,float stroke){
        ClearMask();
        {
            Gdiplus::Bitmap mask(width_,height_,width_*4,PixelFormat32bppPARGB,reinterpret_cast<BYTE*>(mask_));
            Gdiplus::Graphics graphics(&mask);
            graphics.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            if(stroke){Gdiplus::Pen white(Gdiplus::Color(255,255,255,255),stroke);graphics.DrawPath(&white,&path);}
            else {Gdiplus::SolidBrush white(Gdiplus::Color(255,255,255,255));graphics.FillPath(&white,&path);}
            graphics.Flush(Gdiplus::FlushIntentionSync);
        }
    }
public:
    void Text(const std::wstring& value,RECT rect,int size,COLORREF color,const wchar_t* face,int weight,int spacing=0){
        ClearMask();
        // GDI's small grayscale glyphs have few edge levels on layered HWNDs.
        // Rasterize at 4x and reduce coverage, never RGB subpixel color, so
        // translucent backgrounds retain smooth neutral glyph edges.
        const int scale=EnsureTextMask()?TextScale:1;
        const auto target=scale==TextScale?textDc_:maskDc_;
        if(scale==TextScale)std::fill_n(textPixels_,Count()*TextScale*TextScale,DWORD(0));
        const auto font=CreateFontW(-size*scale,0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,face);
        if(!font)return;
        const auto previous=SelectObject(target,font);SetTextCharacterExtra(target,spacing*scale);
        RECT layout{rect.left*scale,rect.top*scale,rect.right*scale,rect.bottom*scale};
        // DrawText centers the unspaced advance. Balance the extra gaps added
        // by SetTextCharacterExtra around the complete visible credential.
        const int tracking=static_cast<int>(value.empty()?0:value.size()-1)*spacing*scale;
        layout.left-=tracking/2;layout.right-=tracking/2;
        DrawTextW(target,value.c_str(),static_cast<int>(value.size()),&layout,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
        SetTextCharacterExtra(target,0);SelectObject(target,previous);DeleteObject(font);GdiFlush();
        if(scale==TextScale){
            for(int y=0;y<height_;++y)for(int x=0;x<width_;++x){
                unsigned sum=0;
                for(int dy=0;dy<TextScale;++dy)for(int dx=0;dx<TextScale;++dx)
                    sum+=textPixels_[std::size_t(y*TextScale+dy)*width_*TextScale+x*TextScale+dx]&255U;
                mask_[std::size_t(y)*width_+x]=(sum+TextScale*TextScale/2)/(TextScale*TextScale);
            }
        }
        Composite(color,255);
    }
    bool Present(HWND window){
        // Clip the compositor backdrop to all covered pixels, including the
        // fractional edge. A binary path clip used to cut off the smooth edge.
        const auto coverage=CreateRectRgn(0,0,0,0);if(!coverage)return false;
        for(int y=0;y<height_;++y){
            int x=0;while(x<width_){
                while(x<width_&&!(pixels_[std::size_t(y)*width_+x]>>24))++x;
                const int left=x;
                while(x<width_&&(pixels_[std::size_t(y)*width_+x]>>24))++x;
                if(left<x){const auto row=CreateRectRgn(left,y,x,y+1);CombineRgn(coverage,coverage,row,RGN_OR);DeleteObject(row);}
            }
        }
        const auto current=CreateRectRgn(0,0,0,0);GetWindowRgn(window,current);
        const bool changed=!EqualRgn(coverage,current);DeleteObject(current);
        if(changed){if(!SetWindowRgn(window,coverage,FALSE)){DeleteObject(coverage);return false;}}
        else DeleteObject(coverage);
        const auto screen=GetDC(nullptr);SIZE size{width_,height_};POINT origin{};
        BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
        const bool result=UpdateLayeredWindow(window,screen,nullptr,&size,dc_,&origin,0,&blend,ULW_ALPHA)!=FALSE;
        if(screen)ReleaseDC(nullptr,screen);return result;
    }
private:
    static constexpr int TextScale=4;
    bool EnsureTextMask(){
        if(textDc_)return textBitmap_&&textPixels_&&previousText_;
        textDc_=CreateCompatibleDC(nullptr);if(!textDc_)return false;
        BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=width_*TextScale;info.bmiHeader.biHeight=-height_*TextScale;
        info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        textBitmap_=CreateDIBSection(textDc_,&info,DIB_RGB_COLORS,reinterpret_cast<void**>(&textPixels_),nullptr,0);
        if(!textBitmap_||!textPixels_)return false;
        previousText_=SelectObject(textDc_,textBitmap_);SetBkMode(textDc_,TRANSPARENT);SetTextColor(textDc_,RGB(255,255,255));return previousText_!=nullptr;
    }
    std::size_t Count()const{return std::size_t(width_)*std::size_t(height_);}
    void ClearMask(){std::fill_n(mask_,Count(),DWORD(0));}
    void Composite(COLORREF color,BYTE opacity,int bottom=-1){
        GdiFlush(); // Finish GDI writes before reading the DIB coverage bytes.
        for(std::size_t i=0;i<Count();++i){
            const unsigned rowOpacity=bottom<0?opacity:static_cast<unsigned>(std::clamp(
                int(opacity)+(bottom-int(opacity))*int(i/width_)/std::max(1,height_-1),0,255));
            const unsigned alpha=((mask_[i]&255U)*rowOpacity+127U)/255U;if(!alpha)continue;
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
    HDC textDc_=nullptr;HBITMAP textBitmap_=nullptr;HGDIOBJ previousText_=nullptr;DWORD* textPixels_=nullptr;
};
}
