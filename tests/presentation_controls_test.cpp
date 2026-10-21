#include "ui/PresentationControls.h"
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace nearcast::ui;
using namespace nearcast::presentation;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    try {
        ControlsFrame codes;codes.pairing={{"WebCast","AB12",""}};
        check(PairingDisplayEntries(codes).size()==1&&PairingDisplayEntries(codes)[0].label=="WebCast","default strip contains only WebCast, no idle AirPlay placeholder");
        codes.airplayPasswords={{"private owner label","1234",""}};
        auto authCodes=PairingDisplayEntries(codes);
        // Stable ASCII-only copy intentionally avoids localization dependencies.
        const std::string expectedLabel="AirPlay";
        check(authCodes.size()==1&&authCodes[0].label==expectedLabel&&authCodes[0].code=="1234","AirPlay label is exactly the untranslated protocol name");
        codes.airplayPasswords={{"bad","BAD",""}};
        check(PairingDisplayEntries(codes)[0].label=="WebCast","invalid/withdrawn challenge cannot hide current WebCast code");
        const auto banner=PairingBannerRect(2,1280,720,96);
        check(banner.x==116&&banner.y==6&&banner.width==1048&&banner.height==44,"code strip is centered with symmetric button gutters");
        const auto highDpi=PairingBannerRect(2,2560,1440,192);
        check(highDpi.x==232&&highDpi.y==12&&highDpi.width==2096&&highDpi.height==88,"code strip preserves physical DPI scaling");
        check(WindowToolbarRect(2560,1440,192).height==112&&PairingStripHeightDip==56,"title strip and password popup share one 56 DIP height");
        check(WindowToolbarRect(0,1440,192).height==0,"minimized geometry remains empty");
        const auto guide=WebCastWaitingRect(false,2,1280,720,96);
        check(guide.x==16&&guide.y==68&&guide.width==1248&&guide.height==636,"idle WebCast guide reserves only the shared top row");
        const auto compact=WebCastWaitingRect(true,2,1280,720,96);
        check(compact.x==844&&compact.y==464&&compact.width==420&&compact.height==240,"existing media retains its layout with a compact corner guide");
        const auto guideDpi=WebCastWaitingRect(false,2,2560,1440,192);
        check(guideDpi.x==2*guide.x&&guideDpi.y==2*guide.y&&guideDpi.height==2*guide.height,"waiting artwork uses actual DPI-scaled bounds");
        check(WebCastWaitingRect(false,1,0,720,96).width==0&&WebCastWaitingRect(false,1,320,100,96).height==0,"invalid or tiny extents do not create an out-of-window guide");
        check(ParsePresentationWindowAction(R"({"type":"window","action":"close"})")==PresentationWindowAction::Hide,"window close is hide, not a route stop or exit");
        check(!ParsePresentationWindowAction(R"({"type":"window","action":"exit"})")&&!ParsePresentationWindowAction(R"({"type":"window","action":1})"),"window bridge accepts only known bounded actions");
        check(PairingBannerRect(2,320,720,96).width==88&&PairingBannerRect(2,320,720,96).height==44,"narrow window scrolls codes without overlapping window buttons");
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
        model.Hold(b,true,20);
        check(!model.Rows(3021)[1].visible,"stationary hover/focus must not pin controls beyond the idle deadline");
        model.Hold(b,true,10000);check(model.Rows(10001)[1].visible,"fresh focus/pointer activity renews a bounded lease");
        model.Hold(b,false,10002);check(!model.Rows(13000)[1].visible,"focus loss or pointer exit cannot reopen an expired toolbar");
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
        model.Update(frame,1280,1000,96,14000);rows=model.Rows(14000);
        check(model.RevealAt(rows[0].toolbar.x+10,rows[0].toolbar.y+10,14000,500),"native body click reveals hidden controls beneath its point");
        check(!model.ControlAllowed(a,14001)&&!model.ControlAllowed(a,14499),"second click cannot hit a newly revealed mute or stop button");
        check(model.ControlAllowed(a,14500),"newly revealed buttons become usable after the native double-click interval");
        check(!model.ControlAllowed(stale,14500)&&!model.ControlAllowed(a,17001),"stale bindings and faded controls cannot submit actions");
        frame.supportsMeeting=true;frame.primary=a.session;
        auto shortcuts=PresentationSidebarShortcuts(frame,1280,720,96);
        check(shortcuts.size()==2&&shortcuts[0].button.x==8&&shortcuts[0].button.width==44&&shortcuts[0].edge.y==56&&shortcuts[1].edge.x==1228,"edge shortcuts include window letterbox space and exclude the caption");
        const auto scaledShortcuts=PresentationSidebarShortcuts(frame,2560,1440,192);
        check(scaledShortcuts.size()==2&&scaledShortcuts[0].button.x==16&&scaledShortcuts[0].edge.y==112&&scaledShortcuts[1].edge.x==2456,"edge shortcut hit zones and buttons follow physical DPI");
        frame.primary.reset();check(PresentationSidebarShortcuts(frame,1280,720,96).empty(),"base split does not intercept source gestures as side navigation");
        frame.primary=a.session;frame.meeting.enabled=false;check(PresentationSidebarShortcuts(frame,1280,720,96).empty(),"disabled presentation exposes no sidebar shortcuts");
        std::cout<<"Presentation controls geometry, reveal, expiry and bridge tests passed\n";
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
}
