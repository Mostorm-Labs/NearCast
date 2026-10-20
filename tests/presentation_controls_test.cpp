#include "ui/PresentationControls.h"
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace nearcast::ui;
using namespace nearcast::presentation;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    try {
        const auto banner=PairingBannerRect(2,1280,720,96);
        check(banner.x==280&&banner.y==68&&banner.width==720&&banner.height==68,"code banner reserves the window toolbar without following its fade");
        const auto highDpi=PairingBannerRect(2,2560,1440,192);
        check(highDpi.x==560&&highDpi.y==136&&highDpi.width==1440&&highDpi.height==136,"code banner preserves physical DPI scaling");
        check(WindowToolbarRect(2560,1440,192).height==112,"transparent title controls retain touch size at high DPI");
        check(WindowToolbarRect(0,1440,192).height==0,"minimized geometry remains empty");
        const auto guide=WebCastWaitingRect(false,2,1280,720,96);
        check(guide.x==16&&guide.y==148&&guide.width==1248&&guide.height==556,"idle WebCast guide reserves the persistent code and title controls");
        const auto compact=WebCastWaitingRect(true,2,1280,720,96);
        check(compact.x==844&&compact.y==464&&compact.width==420&&compact.height==240,"existing media retains its layout with a compact corner guide");
        const auto guideDpi=WebCastWaitingRect(false,2,2560,1440,192);
        check(guideDpi.x==2*guide.x&&guideDpi.y==2*guide.y&&guideDpi.height==2*guide.height,"waiting artwork uses actual DPI-scaled bounds");
        check(WebCastWaitingRect(false,1,0,720,96).width==0&&WebCastWaitingRect(false,1,320,100,96).height==0,"invalid or tiny extents do not create an out-of-window guide");
        check(ParsePresentationWindowAction(R"({"type":"window","action":"close"})")==PresentationWindowAction::Hide,"window close is hide, not a route stop or exit");
        check(!ParsePresentationWindowAction(R"({"type":"window","action":"exit"})")&&!ParsePresentationWindowAction(R"({"type":"window","action":1})"),"window bridge accepts only known bounded actions");
        check(PairingBannerRect(2,320,720,96).height==128,"narrow window stacks codes without dropping a source");
        check(PairingBannerRect(0,1280,720,96).width==0,"no private display entries means no overlay hit island");
        PresentationControls model;
        PresentationControlTarget a{{"A", 9007199254740993ULL},0,12,7};
        PresentationControlTarget b{{"B", 2},1,13,7};
        ControlsFrame frame{1280,720,{{a,{0,0,0,640,720},true,true}, {b,{1,640,0,640,720},false,false}}};
        model.Update(frame,1280,1000,96,0);
        auto rows=model.Rows(0);
        check(rows.size()==2&&!rows[0].visible&&!rows[1].visible,"empty interaction does not expose toolbars");
        check(rows[0].toolbar.x==572&&rows[0].toolbar.y==448&&rows[0].toolbar.width==56&&rows[0].toolbar.height==104,
            "right-center toolbar respects letterboxed 1280x720 canvas, not window midpoint assumptions");
        check(!model.RevealAt(300,60,10),"letterbox touch reveals no unrelated presentation");
        check(model.RevealAt(900,400,10),"a touch or mouse point inside B reveals B");
        check(!model.Rows(10)[0].visible&&model.Rows(10)[1].visible,"reveal is per view and does not mutate audio");
        check(!model.Rows(3011)[1].visible,"idle toolbar expires");
        model.Hold(b,true,20);check(model.Rows(10000)[1].visible,"pointer/focus in toolbar holds controls");
        model.Hold(b,false,10000);check(!model.Rows(13001)[1].visible,"leaving toolbar restarts idle expiry");
        model.Update(frame,2560,2000,192,20);rows=model.Rows(20);
        check(rows[0].toolbar.x==1144&&rows[0].toolbar.y==896&&rows[0].toolbar.width==112,"DPI changes preserve CSS hit size and canvas mapping");
        frame.regions[1].target.bindingGeneration++;
        model.Update(frame,1280,1000,96,30);
        check(!model.Rows(30)[1].visible,"new slot occupant/binding never inherits reveal or focus");
        auto command=ParsePresentationControl(R"({"type":"control","requestId":"1","action":"audio","enabled":false,"target":{"sessionId":"A","sessionGeneration":"9007199254740993","slotId":0,"bindingGeneration":"12","lifecycleGeneration":"7"}})");
        check(command&&command->target==a&&!command->enabled,"64-bit identities survive the WebView string bridge exactly");
        check(!ParsePresentationControl(R"({"type":"control","requestId":"1","action":"audio","enabled":false,"target":{"sessionId":"A","sessionGeneration":9007199254740993,"slotId":0,"bindingGeneration":"12","lifecycleGeneration":"7"}})"),"lossy JS numeric identity is rejected");
        check(!ParsePresentationControl(R"({"type":"control","requestId":"1","action":"stop","target":{"sessionId":"A","sessionGeneration":"1","slotId":0,"bindingGeneration":"12","lifecycleGeneration":"18446744073709551616"}})"),"overflow is rejected");
        check(!ParsePresentationControl("{bad")&&!ParsePresentationControl("null"),"malformed messages fail closed");
        auto stale=a;stale.bindingGeneration++;
        check(!model.Hold(stale,true,100),"stale web hover cannot hold reused slot");
        std::cout<<"Presentation controls geometry, reveal, expiry and bridge tests passed\n";
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
}
