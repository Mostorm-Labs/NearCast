#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <stdexcept>
#include <optional>

namespace nearcast::test {
// Engineering probe: only copy the requested pixel inside this fixture's own
// synthetic window. Never map/save the monitor texture or other applications.
class NativeMonitorPixelProbe {
public:
    explicit NativeMonitorPixelProbe(HWND fixture){
        const auto monitor=MonitorFromWindow(fixture,MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{sizeof(info)};
        if(!GetMonitorInfoW(monitor,&info))throw std::runtime_error("fixture monitor geometry");
        origin_={info.rcMonitor.left,info.rcMonitor.top};
        extent_={info.rcMonitor.right-info.rcMonitor.left,info.rcMonitor.bottom-info.rcMonitor.top};
        winrt::check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr,0,D3D11_SDK_VERSION,device_.put(),nullptr,context_.put()));
        auto dxgi=device_.as<IDXGIDevice>();
        winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice captureDevice{nullptr};
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(),reinterpret_cast<IInspectable**>(winrt::put_abi(captureDevice))));
        auto factory=winrt::get_activation_factory<winrt::Windows::Graphics::Capture::GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        winrt::Windows::Graphics::Capture::GraphicsCaptureItem item{nullptr};
        winrt::check_hresult(factory->CreateForMonitor(monitor,winrt::guid_of<winrt::Windows::Graphics::Capture::GraphicsCaptureItem>(),winrt::put_abi(item)));
        pool_=winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::CreateFreeThreaded(captureDevice,
            winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,2,item.Size());
        session_=pool_.CreateCaptureSession(item);session_.IsCursorCaptureEnabled(false);session_.StartCapture();
    }
    ~NativeMonitorPixelProbe(){if(session_)session_.Close();if(pool_)pool_.Close();}
    std::optional<COLORREF> Sample(HWND fixture,POINT screen){
        if(GetAncestor(WindowFromPoint(screen),GA_ROOTOWNER)!=fixture)throw std::runtime_error("capture pixel left owned fixture");
        auto frame=pool_.TryGetNextFrame();if(!frame)return {};
        const int nativeX=screen.x-origin_.x,nativeY=screen.y-origin_.y;
        if(nativeX<0||nativeY<0||nativeX>=extent_.cx||nativeY>=extent_.cy)throw std::runtime_error("fixture pixel outside selected monitor");
        auto access=frame.Surface().as<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        winrt::com_ptr<ID3D11Texture2D> texture;winrt::check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D),texture.put_void()));
        D3D11_TEXTURE2D_DESC source{};texture->GetDesc(&source);
        const int x=MulDiv(nativeX,source.Width,extent_.cx),y=MulDiv(nativeY,source.Height,extent_.cy);
        if(x<0||y<0||x>=static_cast<int>(source.Width)||y>=static_cast<int>(source.Height))throw std::runtime_error("fixture pixel outside capture monitor");
        D3D11_TEXTURE2D_DESC single{};single.Width=single.Height=single.MipLevels=single.ArraySize=1;single.Format=source.Format;
        single.SampleDesc.Count=1;single.Usage=D3D11_USAGE_STAGING;single.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        winrt::com_ptr<ID3D11Texture2D> staging;winrt::check_hresult(device_->CreateTexture2D(&single,nullptr,staging.put()));
        const D3D11_BOX box{static_cast<UINT>(x),static_cast<UINT>(y),0,static_cast<UINT>(x+1),static_cast<UINT>(y+1),1};
        context_->CopySubresourceRegion(staging.get(),0,0,0,0,texture.get(),0,&box);
        D3D11_MAPPED_SUBRESOURCE mapped{};winrt::check_hresult(context_->Map(staging.get(),0,D3D11_MAP_READ,0,&mapped));
        const auto* bytes=static_cast<const unsigned char*>(mapped.pData);const auto pixel=RGB(bytes[2],bytes[1],bytes[0]);
        context_->Unmap(staging.get(),0);return pixel;
    }
private:
    POINT origin_{};
    SIZE extent_{};
    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool pool_{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession session_{nullptr};
};
}
