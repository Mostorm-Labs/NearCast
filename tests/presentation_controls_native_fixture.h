#pragma once
#include <windows.h>
#include <algorithm>
#include <UIAutomationClient.h>
#include <wrl/client.h>
#include <string>

namespace nearcast::test {
inline bool InvokePresentationButton(HWND owner,POINT point){
    DWORD process=0;GetWindowThreadProcessId(owner,&process);
    if(process!=GetCurrentProcessId())return false;
    if(GetAncestor(WindowFromPoint(point),GA_ROOTOWNER)!=owner)return false;
    const auto initialized=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    if(FAILED(initialized)&&initialized!=RPC_E_CHANGED_MODE)return false;
    struct Apartment{bool initialized;~Apartment(){if(initialized)CoUninitialize();}} apartment{SUCCEEDED(initialized)};
    Microsoft::WRL::ComPtr<IUIAutomation> automation;
    Microsoft::WRL::ComPtr<IUIAutomationElement> element;
    if(FAILED(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&automation)))||FAILED(automation->ElementFromPoint(point,&element))||!element)return false;
    Microsoft::WRL::ComPtr<IUIAutomationTreeWalker> walker;automation->get_ControlViewWalker(&walker);
    HWND rootWindow=GetAncestor(WindowFromPoint(point),GA_ROOT);
    Microsoft::WRL::ComPtr<IUIAutomationElement> root;
    automation->ElementFromHandle(rootWindow,&root);
    Microsoft::WRL::ComPtr<IUIAutomationCondition> all;automation->CreateTrueCondition(&all);
    Microsoft::WRL::ComPtr<IUIAutomationElementArray> items;if(root)root->FindAll(TreeScope_Descendants,all.Get(),&items);
    int count=0;if(items)items->get_Length(&count);
    // Chromium may return a document pane from ElementFromPoint. Resolve the
    // actual button at the same owned point before selecting its action pattern.
    for(int i=0;i<count;++i){
        Microsoft::WRL::ComPtr<IUIAutomationElement> item;items->GetElement(i,&item);
        CONTROLTYPEID type=0;item->get_CurrentControlType(&type);
        if(type!=UIA_ButtonControlTypeId&&type!=UIA_CheckBoxControlTypeId)continue;
        RECT bounds{};item->get_CurrentBoundingRectangle(&bounds);
        if(PtInRect(&bounds,point)){element=std::move(item);break;}
    }
    for(unsigned depth=0;element&&depth<8;++depth){
        CONTROLTYPEID type=0;element->get_CurrentControlType(&type);
        if(type==UIA_ButtonControlTypeId||type==UIA_CheckBoxControlTypeId){
            Microsoft::WRL::ComPtr<IUIAutomationInvokePattern> invoke;
            if(SUCCEEDED(element->GetCurrentPatternAs(UIA_InvokePatternId,IID_PPV_ARGS(&invoke)))&&invoke&&SUCCEEDED(invoke->Invoke()))return true;
            Microsoft::WRL::ComPtr<IUIAutomationTogglePattern> toggle;
            if(SUCCEEDED(element->GetCurrentPatternAs(UIA_TogglePatternId,IID_PPV_ARGS(&toggle)))&&toggle&&SUCCEEDED(toggle->Toggle()))return true;
            Microsoft::WRL::ComPtr<IUIAutomationExpandCollapsePattern> expand;
            if(SUCCEEDED(element->GetCurrentPatternAs(UIA_ExpandCollapsePatternId,IID_PPV_ARGS(&expand)))&&expand){
                ExpandCollapseState state=ExpandCollapseState_LeafNode;expand->get_CurrentExpandCollapseState(&state);
                if(SUCCEEDED(state==ExpandCollapseState_Expanded?expand->Collapse():expand->Expand()))return true;
            }
            Microsoft::WRL::ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
            if(SUCCEEDED(element->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId,IID_PPV_ARGS(&legacy)))&&legacy){
                BSTR action=nullptr;legacy->get_CurrentDefaultAction(&action);const bool actionable=action&&SysStringLen(action);SysFreeString(action);
                if(actionable&&SUCCEEDED(legacy->DoDefaultAction()))return true;
            }
        }
        Microsoft::WRL::ComPtr<IUIAutomationElement> parent;
        if(!walker||FAILED(walker->GetParentElement(element.Get(),&parent)))return false;
        element=std::move(parent);
    }
    return false;
}
inline RECT PresentationFixtureBounds(HWND owner,int requestedWidth,int requestedHeight){
    MONITORINFO monitor{sizeof(monitor)};
    if(!GetMonitorInfoW(MonitorFromWindow(owner,MONITOR_DEFAULTTONEAREST),&monitor))return {0,0,requestedWidth,requestedHeight};
    const auto& work=monitor.rcWork;
    const auto width=std::min<LONG>(requestedWidth,work.right-work.left-32),height=std::min<LONG>(requestedHeight,work.bottom-work.top-32);
    return {work.left+16,work.top+16,work.left+16+width,work.top+16+height};
}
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
