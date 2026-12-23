#include "ui/PresentationControls.h"
#include <nlohmann/json.hpp>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace nearcast::ui;
using namespace nearcast::presentation;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    try {
        check(DefaultTouchbackInputModeForPlatform("windows")==TouchbackInputMode::TouchToMouse,"Windows defaults to gesture control");
        check(DefaultTouchbackInputModeForPlatform("macos")==TouchbackInputMode::TouchToMouse,"macOS defaults to gesture control");
        check(DefaultTouchbackInputModeForPlatform("android")==TouchbackInputMode::Native,"Android defaults to native control");
        check(DefaultTouchbackInputModeForPlatform("unknown")==TouchbackInputMode::TouchToMouse&&ControlsRegion{}.inputMode==TouchbackInputMode::TouchToMouse,"NA20 hardware and unknown sources retain the gesture default");
        ControlsRegion compatibility;
        compatibility.protocol="hid";
        compatibility.touchbackActivation=1;
        std::uint64_t announced=0;
        const auto compatibilityNotice=[&]{return TakeTouchbackCompatibilityNotice(compatibility,announced);};
        compatibility.touchbackSourcePlatform="macos";
        check(compatibilityNotice().Text(UiLanguage::Chinese).empty()&&announced==0,"starting input has no compatibility toast before becoming effective");
        compatibility.touchbackEffective=true;
        compatibility.touchbackSourcePlatform.clear();
        check(compatibilityNotice().Text(UiLanguage::Chinese).empty()&&announced==0,"missing Tail OS can resolve after remote control starts");
        compatibility.touchbackSourcePlatform="macos";
        const auto appleNotice=compatibilityNotice();
        check(appleNotice.Text(UiLanguage::Chinese)==ReceiverText(UiLanguage::Chinese,"noticeAppleTailTouchback")&&
            appleNotice.offerHelp&&announced==1&&compatibilityNotice().Text(UiLanguage::Chinese).empty(),"Apple Tail toast offers help once per activation");
        check(appleNotice.Text(UiLanguage::Japanese)==ReceiverText(UiLanguage::Japanese,"noticeAppleTailTouchback"),
            "an existing Apple Tail toast follows the new language without another activation");
        compatibility.touchbackEffective=false;
        check(compatibilityNotice().Text(UiLanguage::Chinese).empty(),"window pause does not show a compatibility toast");
        compatibility.touchbackEffective=true;
        check(compatibilityNotice().Text(UiLanguage::Chinese).empty(),"resuming the same activation does not repeat the toast");
        ++compatibility.touchbackActivation;
        check(compatibilityNotice().offerHelp&&announced==2,"a new activation shows the Apple Tail toast again");
        ++compatibility.touchbackActivation;
        compatibility.touchbackSourcePlatform="windows";
        check(compatibilityNotice().Text(UiLanguage::Chinese).empty(),"Windows Tail needs no compatibility toast");
        compatibility.protocol="webcast";
        compatibility.touchbackSourcePlatform="macos";
        check(compatibilityNotice().Text(UiLanguage::Chinese).empty(),"macOS app casting needs no Tail advice");
        compatibility.touchbackSourcePlatform="android";
        const auto androidNotice=compatibilityNotice();
        check(androidNotice.Text(UiLanguage::Chinese)==ReceiverText(UiLanguage::Chinese,"noticeTouchbackLimited")&&!androidNotice.offerHelp,"active Android casting gets the compatibility notice");
        ++compatibility.touchbackActivation;
        compatibility.protocol="hid";
        compatibility.touchbackSourcePlatform="linux";
        check(compatibilityNotice().Text(UiLanguage::Chinese)==ReceiverText(UiLanguage::Chinese,"noticeTouchbackLimited"),"other active Tail platforms get the compatibility notice");
        ++compatibility.touchbackActivation;
        compatibility.touchbackSourcePlatform.clear();
        compatibility.touchbackFirmwareNotice=ReceiverText(UiLanguage::Chinese,"noticeTouchbackFirmwareOutdated","Tail");
        const auto firmwareNotice=compatibilityNotice();
        check(firmwareNotice.Text(UiLanguage::Chinese)==compatibility.touchbackFirmwareNotice&&!firmwareNotice.offerHelp&&
            compatibilityNotice().Text(UiLanguage::Chinese).empty(),"a known old firmware takes priority once even when the host OS is missing");
        ControlsFrame codes;codes.pairing={{"WebCast","AB12",""}};
        check(PairingDisplayEntries(codes,false).size()==1&&PairingDisplayEntries(codes,false)[0].label=="WebCast","default strip contains only WebCast, no idle AirPlay placeholder");
        codes.airplayPasswords={{"private owner label","1234",""}};
        auto authCodes=AirPlayPasswordEntries(codes.airplayPasswords);
        // Stable ASCII-only copy intentionally avoids localization dependencies.
        const std::string expectedLabel="AirPlay";
        check(authCodes.size()==1&&authCodes[0].label==expectedLabel&&authCodes[0].code=="1234","AirPlay label is exactly the untranslated protocol name");
        check(PairingDisplayEntries(codes,true).size()==1&&PairingDisplayEntries(codes,true)[0].label=="AirPlay"&&PairingDisplayEntries(codes,true)[0].code=="1234","manually revealed top bar uses current AirPlay content during the shared display lease");
        check(PairingDisplayEntries(codes,false)[0].label=="WebCast"&&PairingDisplayEntries(codes,false)[0].code=="AB12",
            "expired popup lease must remove the AirPlay password from the top bar even while authentication remains pending");
        check(codes.airplayPasswords[0].code=="1234"&&PairingDisplayEntries(codes,true)[0].label=="AirPlay",
            "a fresh display lease can show the retained challenge again without changing protocol credentials");
        codes.pairing.clear();check(PairingDisplayEntries(codes,false).empty(),"no fallback code leaves the expired authentication strip empty");
        codes.pairing={{"WebCast","AB12",""}};
        codes.airplayPasswords.clear();check(PairingDisplayEntries(codes,true)[0].label=="WebCast","withdrawal immediately clears the strip before the display deadline");
        codes.airplayPasswords={{"bad","BAD",""}};
        check(PairingDisplayEntries(codes,true)[0].label=="WebCast","invalid/withdrawn challenge cannot hide current WebCast code");
        const auto banner=PairingBannerRect(2,1280,720,96);
        check(banner.x==116&&banner.y==6&&banner.width==1048&&banner.height==44,"code strip is centered with symmetric button gutters");
        const auto highDpi=PairingBannerRect(2,2560,1440,192);
        check(highDpi.x==232&&highDpi.y==12&&highDpi.width==2096&&highDpi.height==88,"code strip preserves physical DPI scaling");
        check(WindowToolbarRect(2560,1440,192).height==112&&PairingStripHeightDip==56,"title strip and password popup share one 56 DIP height");
        check(WindowToolbarRect(0,1440,192).height==0,"minimized geometry remains empty");
        const auto authBanner=AirPlayPasswordBannerRect(1,1280,720,96),authBannerDpi=AirPlayPasswordBannerRect(2,2560,1440,192);
        check(authBanner.x==460&&authBanner.y==6&&authBanner.width==360&&authBanner.height==44,"AirPlay text has a narrow centered popup-compatible strip");
        check(authBannerDpi.x==2*authBanner.x&&authBannerDpi.y==2*authBanner.y&&authBannerDpi.width==720&&authBannerDpi.height==88,"maximized AirPlay text geometry scales with the native popup");
        check(AirPlayPasswordBannerRect(1,320,720,96).width==88&&AirPlayPasswordBannerRect(0,1280,720,96).width==0,"AirPlay strip preserves button gutters and empty-state geometry");
        const auto toast=PresentationViewToastRect(1280,720,96),toastDpi=PresentationViewToastRect(2560,1440,192);
        check(toast.x==480&&toast.y==628&&toast.width==320&&toast.height==64,"two-level layout toast is centered above the bottom inset");
        check(toastDpi.x==toast.x*2&&toastDpi.y==toast.y*2&&toastDpi.width==640&&toastDpi.height==128,"toast clipping follows physical DPI");
        const auto gridMenu=PresentationMenuRect(false,1280,720,96),presentationMenu=PresentationMenuRect(true,1280,720,96);
        check(gridMenu.width==328&&gridMenu.height==216&&presentationMenu.height==484,"Layout menu includes automatic entry in either layout");
        const auto smallMenu=PresentationMenuRect(true,400,300,192);
        check(smallMenu.width==368&&smallMenu.y==120&&smallMenu.height==164,"small high-DPI menu stays in the client area with a bottom inset");
        const auto layoutMenu=PresentationLayoutMenuRect(1280,720,96),layoutMenuDpi=PresentationLayoutMenuRect(2560,1440,192);
        check(layoutMenu.x==8&&layoutMenu.y==60&&layoutMenu.width==260&&layoutMenu.height==328,"public mode selector and both switches fit the native input bounds");
        check(layoutMenuDpi.x==16&&layoutMenuDpi.y==120&&layoutMenuDpi.width==520&&layoutMenuDpi.height==656,"mode selector bounds scale with physical DPI");
        check(PresentationLayoutMenuRect(2560,1440,192,true).height==856,"automatic control gets a matching native input region at 200% DPI");
        const auto tightLayoutMenu=PresentationLayoutMenuRect(400,300,192);
        check(tightLayoutMenu.width==368&&tightLayoutMenu.height==164&&tightLayoutMenu.y+tightLayoutMenu.height<=300,"mode selector clipping stays inside a small high-DPI client");
        check(PresentationLayoutMenuRect(1280,68,96).width==0&&PresentationLayoutMenuRect(16,720,96).width==0,"no popup hit island exists when the viewport cannot fit its inset");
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
        check(std::abs(rows[0].toolbar.x-584)<.01&&std::abs(rows[0].toolbar.y-400)<.01&&rows[0].toolbar.width==40&&rows[0].toolbar.height==200,
            "four source controls form the Figma right-center rail inside the letterboxed source");
        for(unsigned i=0;i<4;++i){const auto button=SourceControlButtonRect(rows[0],i);
            check(button.x==584&&std::abs(button.y-(400+i*160.0/3))<.01&&button.width==40&&button.height==40,
                "expand, input, audio and stop own distinct vertical click rectangles");}
        check(!model.RevealAt(300,60,10),"letterbox touch reveals no unrelated presentation");
        check(model.RevealAt(900,400,10),"a touch or mouse point inside B reveals B");
        check(!model.Rows(10)[0].visible&&model.Rows(10)[1].visible,"reveal is per view and does not mutate audio");
        frame.touchbackMasterEnabled = false;
        model.Update(frame, 1280, 1000, 96, 10);
        const auto compactRows = model.Rows(10);
        const auto& compactRail = compactRows[1].toolbar;
        const double compactHeight = 3 * SourceControlButtonDip + 2 * SourceControlGapDip;
        check(compactRows[1].visible && compactRail.width == rows[1].toolbar.width &&
            std::abs(compactRail.height - compactHeight) < .01 &&
            std::abs(compactRail.y + compactRail.height / 2 - 500) < .01,
            "master off keeps the revealed source centered with three button slots");
        const auto lastButton = SourceControlButtonRect(compactRows[1], 2);
        check(std::abs(lastButton.y + lastButton.height - compactRail.y - compactRail.height) < .01,
            "the stop button ends at the shortened native rail");
        frame.touchbackMasterEnabled = true;
        model.Update(frame, 1280, 1000, 96, 10);
        check(model.Rows(10)[1].visible && model.Rows(10)[1].toolbar.height == rows[1].toolbar.height,
            "reenabling the master restores the four slots without a new reveal");
        auto sidebar = frame;
        sidebar.supportsMeeting = true;
        sidebar.meetingView = MeetingView::Sidebar;
        sidebar.primary = a.session;
        sidebar.regions[1].audioLocked = true;
        model.Update(sidebar, 1280, 1000, 96, 11);
        const auto waiting = model.Rows(11);
        check(waiting[0].toolbar.height == 200 && waiting[1].visible &&
            waiting[1].preview && std::abs(waiting[1].toolbar.height - 280.0 / 3) < .01 &&
            std::abs(waiting[1].toolbar.y + waiting[1].toolbar.height / 2 - 500) < .01,
            "a locked preview loses both audio and input slots and recenters");
        sidebar.primary = b.session;
        sidebar.regions[0].audioLocked = true;
        sidebar.regions[1].audioLocked = false;
        model.Update(sidebar, 1280, 1000, 96, 12);
        const auto promoted = model.Rows(12);
        check(promoted[1].visible && promoted[1].toolbar.height == 200 &&
            std::abs(promoted[0].toolbar.height - 280.0 / 3) < .01,
            "switching primary moves the audio and input slots without another reveal");
        sidebar.touchbackMasterEnabled = false;
        model.Update(sidebar, 2560, 2000, 192, 13);
        const auto demoted = model.Rows(13);
        const auto stop = SourceControlButtonRect(demoted[0], 1);
        check(std::abs(demoted[0].toolbar.height - 560.0 / 3) < .01 &&
            std::abs(stop.y + stop.height - demoted[0].toolbar.y - demoted[0].toolbar.height) < .01,
            "with input off the high-DPI preview ends at the second button");
        sidebar.regions[0].audioLocked = false;
        model.Update(sidebar, 1280, 1000, 96, 14);
        check(std::abs(model.Rows(14)[0].toolbar.height - 440.0 / 3) < .01,
            "an independently controllable preview keeps its audio slot");
        auto lockedSplit = frame;
        lockedSplit.regions[0].audioLocked = true;
        model.Update(lockedSplit, 1280, 1000, 96, 15);
        check(model.Rows(15)[0].toolbar.height == 200, "a lock outside Sidebar still reserves the disabled audio action");
        check(!model.Rows(3011)[1].visible,"idle toolbar expires");
        model.Hold(b,true,20);
        check(!model.Rows(3021)[1].visible,"stationary hover/focus must not pin controls beyond the idle deadline");
        model.Hold(b,true,10000);check(model.Rows(10001)[1].visible,"fresh focus/pointer activity renews a bounded lease");
        model.Hold(b,false,10002);check(!model.Rows(13000)[1].visible,"focus loss or pointer exit cannot reopen an expired toolbar");
        model.Update(frame,2560,2000,192,20);rows=model.Rows(20);
        check(std::abs(rows[0].toolbar.x-1168)<.01&&std::abs(rows[0].toolbar.y-800)<.01&&rows[0].toolbar.width==80&&rows[0].toolbar.height==400,"DPI changes preserve the four-button right-center rail");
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
        check(shortcuts.size()==2&&shortcuts[0].edge.y==56&&shortcuts[1].edge.x==1228,"edge shortcuts include window letterbox space and exclude the caption");
        const auto scaledShortcuts=PresentationSidebarShortcuts(frame,2560,1440,192);
        check(scaledShortcuts.size()==2&&scaledShortcuts[0].edge.y==112&&scaledShortcuts[1].edge.x==2456,"edge gesture hit zones follow physical DPI");
        frame.primary.reset();check(PresentationSidebarShortcuts(frame,1280,720,96).empty(),"base split does not intercept source gestures as side navigation");
        frame.primary=a.session;frame.meeting.enabled=false;check(PresentationSidebarShortcuts(frame,1280,720,96).empty(),"disabled presentation exposes no sidebar shortcuts");
        ControlsFrame noticeFrame;noticeFrame.supportsMeeting=true;noticeFrame.primary=a.session;noticeFrame.meetingView=MeetingView::Focus;
        noticeFrame.regions={{a,{0,0,0,1280,720},false,false,false,"airplay",10}};
        FocusAdmissionNotice notice;notice.Update(noticeFrame,100);
        check(notice.Text(100).empty(),"initial Focus snapshot does not invent a join");
        noticeFrame.regions.push_back({b,{1,0,0,1280,720,false},false,false,false,"webcast",11});notice.Update(noticeFrame,200);
        check(notice.Text(200)=="WebCast joined. Double-click to show all.","hidden committed WebCast admission receives the approved wording");
        noticeFrame.regions[1].nativeWebCastApp=true;notice.Update(noticeFrame,4300);
        check(notice.Text(4300)=="NearHub Cast joined. Double-click to show all.","late native app metadata refines the existing WebCast join");
        notice.Update(noticeFrame,5100);check(!notice.Text(5199).empty()&&notice.Text(5200).empty(),"polls cannot extend the five-second notice");
        noticeFrame.regions[1].admissionSequence=12;noticeFrame.regions[1].protocol="hid";notice.Update(noticeFrame,5300);
        noticeFrame.regions.push_back({{{"C",1},2,14,7},{2,0,0,1280,720,false},false,false,false,"airplay",13});notice.Update(noticeFrame,5400);
        check(notice.Text(5400)=="NearHub Cast Device / AirPlay joined. Double-click to show all.","rapid admissions retain the separate hardware product name");
        noticeFrame.regions[1].geometry.visible=true;noticeFrame.regions[1].admissionSequence=14;notice.Update(noticeFrame,5500);
        check(notice.Text(5500)=="NearHub Cast Device / AirPlay joined. Double-click to show all.","visible automatic primary does not produce a hidden-source notice");
        noticeFrame.meetingView=MeetingView::Sidebar;notice.Update(noticeFrame,5600);check(notice.Text(5600).empty(),"leaving Focus dismisses notice immediately");
        noticeFrame.meetingView=MeetingView::Focus;notice.Update(noticeFrame,5700);check(notice.Text(5700).empty(),"entering Focus does not announce existing previews");
        for(auto& r:noticeFrame.regions)++r.target.lifecycleGeneration;
        noticeFrame.regions[1].admissionSequence=1;notice.Update(noticeFrame,5800);check(notice.Text(5800).empty(),"lifecycle replacement establishes a new baseline instead of reporting recovery as admission");
        noticeFrame.regions[1].admissionSequence=15;noticeFrame.regions[1].protocol="untrusted label";noticeFrame.regions[1].geometry.visible=false;
        notice.Update(noticeFrame,5900);check(notice.Text(5900).empty(),"only canonical protocol labels enter a notice");
        const auto noticeRect=PresentationViewToastRect(1280,720,96,true),noticeDpi=PresentationViewToastRect(2560,1440,192,true);
        check(noticeRect.width==520&&noticeRect.height==64&&noticeDpi.width==1040&&noticeDpi.x==noticeRect.x*2,"admission notice uses one compact DPI-projected rectangle");
        const auto helpToast=PresentationViewToastRect(2560,1440,192,true,true);
        check(helpToast.width==1040&&helpToast.height==208&&helpToast.y+helpToast.height==1384,"the help action adds a scaled row above the same toast inset");
        check(PresentationViewToastRect(360,720,96,true).height==88,"narrow message toasts support longer translations");
        const auto help=PresentationTouchbackHelpRect(720,600,192);
        check(help.x==24&&help.y==24&&help.width==672&&help.height==552,"help fits a narrow high-DPI receiver window");
        ControlsFrame compactCards;compactCards.canvasWidth=1280;compactCards.canvasHeight=720;
        compactCards.regions={{a,{0,1075.2,160,204.8,115.2},false,false},{b,{1,1075.2,291.2,204.8,115.2},false,false}};
        for(const auto dpi:{96U,144U,192U,288U}){
            model.Update(compactCards,1280,720,dpi,0);const auto previews=model.Rows(0);
            for(const auto& preview:previews){const auto& r=preview.toolbar;const auto& area=preview.area;
                check(r.x>=area.x&&r.y>=area.y&&r.x+r.width<=area.x+area.width&&r.y+r.height<=area.y+area.height,"compact source controls remain inside their own card");
                check(std::abs(r.height/r.width-5)<.01,"compact cards preserve the whole four-button rail without overflow");
            }
        }
        ControlsFrame cycle;
        cycle.supportsMeeting=true;cycle.primary=a.session;cycle.meetingView=MeetingView::Focus;
        check(PresentationSourceExpanded(cycle,a.session,false)&&!PresentationSourceExpanded(cycle,b.session,true),"Focus uses the restore icon only for the focused source");
        cycle.meetingView=MeetingView::Sidebar;
        check(!PresentationSourceExpanded(cycle,a.session,true),"OS fullscreen does not mislabel the source-level Focus action in Sidebar");
        cycle.meeting.enabled=false;
        check(PresentationSourceExpanded(cycle,a.session,true)&&!PresentationSourceExpanded(cycle,a.session,false),"ordinary mode tracks actual window fullscreen");
        cycle.meeting.enabled=true;cycle.supportsMeeting=false;
        check(PresentationSourceExpanded(cycle,b.session,true),"non-presentation hosts track the window's restore state");
        cycle.supportsMeeting=true;cycle.primary.reset();cycle.meetingView=MeetingView::Split;
        check(cycle.meeting.focusOnDoubleClick&&!cycle.meeting.gridOnDoubleClick,"default is Focus on and Split cycle off");
        for(bool focus:{false,true})for(bool split:{false,true}){
            cycle.meeting.focusOnDoubleClick=focus;cycle.meeting.gridOnDoubleClick=split;
            cycle.primary.reset();cycle.meetingView=MeetingView::Split;
            check(PresentationDoubleClickAction(cycle,a.session)==PresentationControlAction::SetPrimary,"every setting combination enters Sidebar from Split");
            cycle.primary=a.session;cycle.meetingView=MeetingView::Sidebar;
            const auto action=PresentationDoubleClickAction(cycle,a.session);
            check(focus?action==PresentationControlAction::SetFocusView:split?action==PresentationControlAction::EndPrimary:!action,"Sidebar next action follows both independent preferences");
            check(PresentationDoubleClickAction(cycle,b.session)==PresentationControlAction::SetPrimary,"preview always selects main without collapsing to Split");
            cycle.meetingView=MeetingView::Focus;
            check(PresentationDoubleClickAction(cycle,a.session)==(split?PresentationControlAction::EndPrimary:PresentationControlAction::SetPrimary),"Focus returns to Split only when included in cycle");
        }
        ControlsFrame touchFrame;touchFrame.regions={{a,{0,0,0,640,720},false,false},{b,{1,640,0,640,720},false,false}};
        touchFrame.regions[0].protocol="webcast";touchFrame.regions[1].protocol="airplay";
        check(!SupportsTouchbackSource(touchFrame.regions[0]),"unclassified WebCast is video-only");
        touchFrame.regions[0].desktopSource=true;touchFrame.regions[0].touchbackSupported=true;
        PresentationTouchbackInput input;input.Update(touchFrame,1280,720);
        std::uint64_t sampleId=0;
        const auto pointer=[&](PresentationTouchPhase phase,std::uint32_t id,double x,double y){++sampleId;input.Sample(sampleId,sampleId*1000,{{id,phase,x,y}});};
        check(input.Available()&&!input.Enabled(),"touchback starts off with an eligible picture");
        pointer(PresentationTouchPhase::Down,1,320,360);
        check(input.TakeSamples().empty(),"disabled picture input produces no remote samples");
        check(input.SetEnabled(true),"receiver explicitly enables touchback");
        pointer(PresentationTouchPhase::Down,2,960,360);
        pointer(PresentationTouchPhase::Move,3,320,360);pointer(PresentationTouchPhase::Up,3,320,360);
        pointer(PresentationTouchPhase::Down,4,320,20);
        check(input.TakeSamples().empty(),"AirPlay, orphan contacts and local header never generate touchback");
        pointer(PresentationTouchPhase::Down,1,320,360);pointer(PresentationTouchPhase::Move,1,960,360);
        auto samples=input.TakeSamples();
        check(samples.size()==2&&samples[0].target==a&&samples[0].contacts[0].x==0.5&&samples[0].contacts[0].y==0.5&&samples[1].target==a&&samples[1].contacts[0].x==1,"contact remains pinned to its original picture and clamps outside it");
        input.SetEnabled(false);samples=input.TakeSamples();
        check(samples.size()==1&&samples[0].contacts[0].phase==PresentationTouchPhase::Cancel&&samples[0].target==a,"exit cancels the active old target");
        input.SetEnabled(true);pointer(PresentationTouchPhase::Down,1,320,360);input.TakeSamples();
        ++touchFrame.regions[0].target.bindingGeneration;input.Update(touchFrame,1280,720);samples=input.TakeSamples();
        check(samples.size()==1&&samples[0].target==a&&samples[0].contacts[0].phase==PresentationTouchPhase::Cancel,"rebind cancels old generation without forwarding it to replacement");
        pointer(PresentationTouchPhase::Move,1,320,360);check(input.TakeSamples().empty(),"rebind requires a fresh Down");
        pointer(PresentationTouchPhase::Down,1,320,360);input.TakeSamples();input.Update(touchFrame,2560,1440);samples=input.TakeSamples();
        check(samples.size()==1&&samples[0].contacts[0].phase==PresentationTouchPhase::Cancel,"physical resize cancels the old coordinate projection");
        touchFrame.regions[1].protocol="webcast";touchFrame.regions[1].desktopSource=true;touchFrame.regions[1].touchbackSupported=true;input.Update(touchFrame,1280,720);
        ++sampleId;input.Sample(sampleId,sampleId*1000,{{1,PresentationTouchPhase::Down,320,360},{2,PresentationTouchPhase::Down,960,360}});samples=input.TakeSamples();
        check(samples.size()==2&&samples[0].target==touchFrame.regions[0].target&&samples[1].target==b,"one OS sample splits only at different presentation targets");
        input.SetEnabled(false);samples=input.TakeSamples();check(samples.size()==2,"disable releases both targets");
        input.SetEnabled(true);pointer(PresentationTouchPhase::Down,65535,320,360);
        pointer(PresentationTouchPhase::Move,65535,330,370);pointer(PresentationTouchPhase::Up,65535,330,370);samples=input.TakeSamples();
        check(samples.size()==3&&samples[0].contacts[0].contactId==65535&&samples[1].contacts[0].contactId==65535&&samples[2].contacts[0].contactId==65535&&samples[2].contacts[0].phase==PresentationTouchPhase::Up,"opaque u16 pointer ID remains stable through the lifecycle");
        touchFrame.regions[0].sourceAspectRatio=4.0/3.0;
        input.Update(touchFrame,1280,720);
        pointer(PresentationTouchPhase::Down,1,320,120);
        pointer(PresentationTouchPhase::Move,1,320,360);
        samples=input.TakeSamples();
        check(samples.size()==2&&samples[0].contacts[0].x==0.5&&samples[0].contacts[0].y==0.0&&samples[1].contacts[0].x==0.5&&samples[1].contacts[0].y==0.5,
            "touch mapping excludes letterbox inside a presentation slot");
        pointer(PresentationTouchPhase::Up,1,640,360);input.TakeSamples();
        input.SetEnabled(false);input.TakeSamples();
        touchFrame.regions[0].geometry={0,0,0,1280,720};input.Update(touchFrame,1280,720);input.SetEnabled(true);
        pointer(PresentationTouchPhase::Down,1,160,360);pointer(PresentationTouchPhase::Move,1,640,360);samples=input.TakeSamples();
        check(samples.size()==2&&samples[0].contacts[0].x==0.0&&samples[0].contacts[0].y==0.5&&samples[1].contacts[0].x==0.5&&samples[1].contacts[0].y==0.5,
            "touch mapping excludes side letterbox inside a wide presentation slot");
        pointer(PresentationTouchPhase::Up,1,640,360);input.TakeSamples();
        touchFrame.regions[0].geometry={0,0,0,640,720};input.Update(touchFrame,1280,720);input.SetEnabled(true);
        pointer(PresentationTouchPhase::Down,1,320,360);input.TakeSamples();
        for(int i=0;i<200;++i)pointer(PresentationTouchPhase::Move,1,320+i,360);
        samples=input.TakeSamples();check(!input.Enabled()&&samples.size()<=65&&!samples.empty()&&samples.back().contacts[0].phase==PresentationTouchPhase::Cancel,"queue pressure disables input while preserving terminal Cancel");
        touchFrame.regions[0].protocol="airplay";touchFrame.regions[1].geometry.visible=false;input.Update(touchFrame,1280,720);
        check(!input.Available()&&!input.SetEnabled(true),"no visible WebCast means input cannot be enabled");
        touchFrame.regions[0].protocol="hid";touchFrame.regions[0].touchbackSupported=false;input.Update(touchFrame,1280,720);
        check(!input.Available()&&!input.SetTargetEnabled(touchFrame.regions[0].target,true),"HID without authenticated input capability cannot capture Touch");
        touchFrame.regions[0].touchbackSourceSupported=true;input.Update(touchFrame,1280,720);
        check(SupportsTouchbackSource(touchFrame.regions[0])&&!input.Available()&&!input.SetTargetEnabled(touchFrame.regions[0].target,true),"supported NA20 awaiting input context must not be mislabeled as unsupported or capture input");
        touchFrame.regions[0].touchbackSupported=true;input.Update(touchFrame,1280,720);
        check(input.SetTargetEnabled(touchFrame.regions[0].target,true,2),"authenticated HID target arms the common sampler");
        pointer(PresentationTouchPhase::Down,23,320,360);samples=input.TakeSamples();
        check(samples.size()==1&&samples.front().target==touchFrame.regions[0].target&&samples.front().contacts.front().phase==PresentationTouchPhase::Down,"HID physical sample retains exact target");
        input.SetInputActive(false);samples=input.TakeSamples();
        check(samples.size()==1&&samples.front().contacts.front().phase==PresentationTouchPhase::Cancel&&input.TargetArmed(touchFrame.regions[0].target),"HID window pause releases contact and keeps opt-in");
        input.SetInputActive(true);pointer(PresentationTouchPhase::Down,24,320,360);input.TakeSamples();
        touchFrame.regions[0].touchbackSupported=false;input.Update(touchFrame,1280,720);samples=input.TakeSamples();
        check(!input.TargetArmed(touchFrame.regions[0].target)&&samples.size()==1&&samples.front().contacts.front().phase==PresentationTouchPhase::Cancel,"HID capability withdrawal cancels capture before dropping readiness");
        check(SupportsTouchbackSource(touchFrame.regions[0]),"native readiness withdrawal does not change the NA20 source category");
        {
            PresentationTouchbackInput scroll;auto frame=touchFrame;auto& region=frame.regions[0];region.protocol="webcast";region.desktopSource=true;region.touchbackSupported=true;
            frame.regions.resize(1);scroll.Update(frame,1280,720,56,1);axent::input::Limits limits;limits.allow_mouse=true;limits.allow_detent_wheel=true;limits.buttons_mask=3;
            check(scroll.SetTargetEnabled(region.target,true,0,0,limits,TouchbackInputMode::TouchToMouse,{}),"diagnostic gesture target");
            scroll.Sample(1,1000,{{51,PresentationTouchPhase::Down,320,300}});
            scroll.Sample(2,2000,{{51,PresentationTouchPhase::Move,320,350}});
            scroll.Sample(3,3000,{{51,PresentationTouchPhase::Up,320,350}});
            const auto samples=scroll.TakeSamples();const auto diagnostic=nlohmann::json::parse(scroll.ScrollDiagnosticsJson());
            check(diagnostic["motionDip"]["positiveY"]==50&&diagnostic["generatedDetent120"]["positiveY"]==150,"read-only counters preserve default 1x gesture gain");
            check(!samples.empty()&&samples.front().mouse.wheel_y==150,"diagnostics never change emitted wheel delta");
        }
        std::cout<<"Presentation controls geometry, reveal, expiry and bridge tests passed\n";
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
}
