#include "ui/ChromeMaterialSurface.h"
#include <iostream>
#include <set>
#include <stdexcept>
using namespace nearcast::ui;
void check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
int main(){try{
    for(const unsigned dpi:{96U,120U,144U,192U}){
        const auto px=[&](int value){return MulDiv(value,dpi,96);};
        const int width=px(280),height=px(64);
        ChromeMaterialSurface text(nullptr,width,height);check(text.Valid(),"offscreen native text surface");
        text.Text(L"PSRB",{px(8),px(12),width-px(8),px(48)},px(24),RGB(255,255,255),L"Consolas",FW_SEMIBOLD,px(3));
        std::set<unsigned> edges;unsigned opaque=0;int first=width,last=-1;
        for(int y=0;y<height;++y)for(int x=0;x<width;++x){
            const auto pixel=text.ArgbPixels()[y*width+x],alpha=pixel>>24;
            check(((pixel>>16)&255)==alpha&&((pixel>>8)&255)==alpha&&(pixel&255)==alpha,"transparent text uses neutral premultiplied coverage without colored fringes");
            if(alpha){first=std::min(first,x);last=std::max(last,x);check(y>=px(12)&&y<px(48),"text stays within its layout line");}
            if(alpha&&alpha<255)edges.insert(alpha);if(alpha==255)++opaque;
        }
        std::cout<<"text dpi="<<dpi<<" partialLevels="<<edges.size()<<" opaque="<<opaque<<" width="<<last-first+1<<" centerDelta="<<(first+last+1-width)/2.0<<std::endl;
        check(opaque>=40,"credential glyph cores remain opaque and legible");
        check(edges.size()>=64,"native credential curves need at least 64 distinct grayscale edge levels");
        check(std::abs((first+last+1)-width)<=px(4),"spaced credential is centered as one line");
        check(text.ArgbPixels()[0]==0,"outside the text no backing rectangle is painted");
    }
    std::cout<<"Native text coverage, centering, opacity and DPI checks passed\n";return 0;
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
