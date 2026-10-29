#include "presentation/GridLayoutEngine.h"
#include "presentation/PresentationLayoutEngine.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace nearcast::presentation;
namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void near(double actual, double expected, const char* message) {
    require(std::abs(actual - expected) < 0.00001, message);
}
void contentTarget() {
    const auto result = PresentationLayoutEngine::Plan(LayoutMode::AutoFitContent,
        {{8, 16.0/9}, {3, 498.0/1080}}, {1920,1080});
    require(result && result->size()==2, "two valid sources must produce two regions");
    near((*result)[0].width,1422,"Auto Fit Content must give landscape the width remaining after a full-height 498px portrait, not a fixed half");
    near((*result)[1].x,1422,"portrait must follow landscape without overlap");
    near((*result)[1].width,498,"portrait must fit near canvas height");
}
void strategies() {
    const auto plan=[](LayoutMode mode, const std::vector<LayoutContent>& sources, SurfaceExtent surface=SurfaceExtent{1920,1080}) {
        const auto result=PresentationLayoutEngine::Plan(mode,sources,surface);
        require(bool(result),"valid plan must exist");return *result;
    };
    const auto fixed=plan(LayoutMode::FixedRatio,{{8,16.0/9},{3,498.0/1080}});
    require(fixed==std::vector<SlotGeometry>{{8,0,0,960,1080},{3,960,0,960,1080}},"Fixed Ratio must preserve exact equal regions regardless of content");
    const auto ipad=plan(LayoutMode::AutoFitContent,{{8,16.0/9},{3,0.75}});
    near(ipad[0].width,1110,"wider portrait must leave 1110px for landscape");
    near(ipad[1].width,810,"3:4 portrait must receive 810px at full canvas height");
    const auto reverse=plan(LayoutMode::AutoFitContent,{{3,498.0/1080},{8,16.0/9}});
    near(reverse[0].width,498,"portrait-left must remain on the left");near(reverse[1].x,498,"landscape-right must receive the remainder");
    const auto equal=plan(LayoutMode::AutoFitContent,{{8,16.0/9},{3,16.0/9}});
    require(equal==fixed,"equal actual display ratios must naturally produce equal halves");
    const auto wide=plan(LayoutMode::AutoFitContent,{{8,4.0/3},{3,16.0/9}});
    near(wide[0].width,822.8571428571429,"different landscape ratios must be content weighted, not orientation-only");
    for(const auto invalid: {0.0,-1.0,std::numeric_limits<double>::infinity(),std::numeric_limits<double>::quiet_NaN()}) {
        require(plan(LayoutMode::AutoFitContent,{{8,invalid},{3,16.0/9}})==fixed,"unavailable ratio must safely fall back to fixed halves");
    }
    const auto bounded=plan(LayoutMode::AutoFitContent,{{8,16.0/9},{3,0.01}});
    near(bounded[0].width,1536,"landscape may not starve its peer beyond 80 percent");near(bounded[1].width,384,"minimum region must remain 20 percent");
    const auto portraitCanvas=plan(LayoutMode::AutoFitContent,{{8,16.0/9},{3,0.75}},{600,1000});
    near(portraitCanvas[1].width,480,"narrow canvas must also enforce the opposite readability bound");
    require(plan(LayoutMode::AutoFitContent,{{3,0.75}})==std::vector<SlotGeometry>{{3,0,0,1920,1080}},"single source must use the full canvas");
    require(plan(LayoutMode::AutoFitContent,{})==std::vector<SlotGeometry>{},"empty presentation must have no regions");
    const auto grid=GridLayoutEngine::Layout({8,3,5},{1920,1080});
    require(plan(LayoutMode::AutoFitContent,{{8,0.5},{3,2},{5,1}})==*grid,"three-plus sources must retain established grid policy");
    require(!PresentationLayoutEngine::Plan(LayoutMode::AutoFitContent,{{3,1},{3,2}},{1920,1080}),"duplicate slots must be rejected");
    require(!PresentationLayoutEngine::Plan(LayoutMode::AutoFitContent,{{3,1}},{0,1080}),"zero canvas must be rejected");
    require(!PresentationLayoutEngine::Plan(static_cast<LayoutMode>(99),{{3,1}},{1920,1080}),"unknown mode must be rejected");
    require(ParseLayoutMode("fixed-ratio")==LayoutMode::FixedRatio && ParseLayoutMode("auto-fit-content")==LayoutMode::AutoFitContent && !ParseLayoutMode("surprise"),"public selector must accept only supported layout names");
}
void stableAndSmooth() {
    PresentationLayoutEngine engine(LayoutMode::AutoFitContent);
    const std::vector<LayoutContent> equal{{8,16.0/9,1},{3,16.0/9,1}}, phone{{8,16.0/9,1},{3,498.0/1080,1}};
    auto current=engine.Update(equal,{1920,1080},0);
    require(current && (*current)[0].width==960 && !engine.Settling(),"initial equal layout must be stable");
    near((*engine.Update(phone,{1920,1080},10))[0].width,960,"new ratio must not instantly resize peer");
    require(engine.Settling(),"pending stability must keep the control lane ticking");
    near((*engine.Update(phone,{1920,1080},309))[0].width,960,"ratio must remain unchanged before stability interval");
    near((*engine.Update(phone,{1920,1080},310))[0].width,960,"accepted target starts animation at current geometry");
    current=engine.Update(phone,{1920,1080},460);
    near((*current)[0].width,1191,"halfway animation must interpolate smoothly, not jump to target");
    near((*current)[1].x,1191,"animated regions must remain adjacent");near((*current)[0].width+(*current)[1].width,1920,"animated regions must cover canvas without overlap");
    near((*engine.Update(phone,{1920,1080},610))[0].width,1422,"animation must settle at exact target");require(!engine.Settling(),"completed transition must stop animation ticks");
    auto jitter=phone;jitter[1].displayAspectRatio+=0.00001;
    near((*engine.Update(jitter,{1920,1080},900))[0].width,1422,"subpixel content jitter must not move the peer");require(!engine.Settling(),"tiny jitter must not keep polling forever");
    engine.Update(equal,{1920,1080},1000);
    engine.Update(phone,{1920,1080},1100);
    require(!engine.Settling(),"return to committed target must cancel an unaccepted transient");
    engine.Update(equal,{1920,1080},1200);
    auto replacement=equal;replacement[1].bindingGeneration=2;
    engine.Update(replacement,{1920,1080},1499);
    near((*engine.Update(replacement,{1920,1080},1500))[0].width,1422,"a new slot occupant must not inherit old occupant stability time");
    engine.Update(replacement,{1920,1080},1799);
    near((*engine.Update(replacement,{1920,1080},1949))[0].width,1191,"replacement must animate only after its own stable observation");
    engine.SetMode(LayoutMode::FixedRatio);
    require((*engine.Update(phone,{1920,1080},2000))[0].width==960 && !engine.Settling(),"switch to fixed mode must clear pending adaptive state");
    engine.Reset();
    require(engine.Update({}, {1920,1080},0)->empty(),"reset must discard previous monotonic epoch and geometry");
}
void topologyAndRetarget() {
    PresentationLayoutEngine engine(LayoutMode::AutoFitContent);
    engine.Update({{8,16.0/9,1},{3,498.0/1080,1}},{1920,1080},0);
    auto first=engine.Update({{3,498.0/1080,1}},{1920,1080},10);
    require(first && first->size()==1 && (*first)[0].slotId==3,"withdrawn source must disappear immediately without reassigning survivor slot");
    near((*first)[0].x,1422,"survivor expansion starts at its previous position");
    const auto halfway=engine.Update({{3,498.0/1080,1}},{1920,1080},160);
    near((*halfway)[0].x,711,"survivor must move smoothly toward center/full canvas");near((*halfway)[0].width,1209,"survivor width must expand smoothly");
    const auto rejoin=engine.Update({{8,16.0/9,2},{3,498.0/1080,1}},{1920,1080},160);
    near((*rejoin)[1].x,711,"new arrival during animation must retarget from current survivor geometry");
    near((*rejoin)[0].width,711,"arrival fills the free side, not a historical fixed slot rectangle");
    const auto end=engine.Update({{8,16.0/9,2},{3,498.0/1080,1}},{1920,1080},460);
    near((*end)[0].width,1422,"rejoined presentation must converge without changing source order");
    const auto backwards=engine.Update({{8,16.0/9,2},{3,498.0/1080,1}},{1920,1080},400);
    require(backwards==end,"late control timestamps may not rewind a finished animation");
    const auto resized=engine.Update({{8,16.0/9,2},{3,498.0/1080,1}},{1280,720},500);
    near((*resized)[0].width,948,"canvas changes must preserve normalized current geometry and recompute target");
    engine.Update({}, {1280,720},600);
    const auto restart=engine.Update({{3,0.75,5}},{1280,720},601);
    require(restart==std::vector<SlotGeometry>{{3,0,0,1280,720}},"new presentation after idle must start full canvas, without stale animation");
}
}
int main(){try{contentTarget();
    strategies();stableAndSmooth();topologyAndRetarget();
    std::cout<<"PresentationLayoutEngineTest passed\n";return 0;
}catch(const std::exception& e){std::cerr<<"PresentationLayoutEngineTest: "<<e.what()<<'\n';return 1;}}
