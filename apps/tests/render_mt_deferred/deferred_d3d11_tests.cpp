#include "av/render/render_mt/deferred_recording.hpp"
#include <d3dcompiler.h>
#include <d3d11sdklayers.h>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <cstring>
using namespace av::render_mt;
void check(bool ok) { if (!ok) throw std::runtime_error("D3D11 fixture check failed"); }
void require(HRESULT hr) { if (FAILED(hr)) throw std::runtime_error("HRESULT "+std::to_string(hr)); }
ComPtr<ID3DBlob> compile(const char* source, const char* target) {
    ComPtr<ID3DBlob> code, errors;
    require(D3DCompile(source,std::strlen(source),nullptr,nullptr,nullptr,"main",target,
        0,0,code.GetAddressOf(),errors.GetAddressOf()));
    return code;
}
int main() try {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> immediate;
    HRESULT hr=D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,
        D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,device.GetAddressOf(),
        nullptr,immediate.GetAddressOf());
    if(hr==DXGI_ERROR_SDK_COMPONENT_MISSING) {
        std::cerr<<"SKIP: D3D11 debug layer unavailable\n"; return 77;
    }
    require(hr);
    ComPtr<ID3D11InfoQueue> info;
    require(device.As(&info));
    info->ClearStoredMessages();
    auto vs_code=compile("float4 main(uint i:SV_VertexID):SV_Position {return float4(i==2?3:-1,i==1?3:-1,0,1);}","vs_4_0");
    auto red_code=compile("float4 main():SV_Target{return float4(1,0,0,1);}","ps_4_0");
    auto green_code=compile("float4 main():SV_Target{return float4(0,1,0,1);}","ps_4_0");
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> red, green;
    require(device->CreateVertexShader(vs_code->GetBufferPointer(),vs_code->GetBufferSize(),nullptr,vs.GetAddressOf()));
    require(device->CreatePixelShader(red_code->GetBufferPointer(),red_code->GetBufferSize(),nullptr,red.GetAddressOf()));
    require(device->CreatePixelShader(green_code->GetBufferPointer(),green_code->GetBufferSize(),nullptr,green.GetAddressOf()));
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=8;desc.Height=8;desc.MipLevels=1;desc.ArraySize=1;
    desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;
    desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> texture, staging;
    ComPtr<ID3D11RenderTargetView> target;
    require(device->CreateTexture2D(&desc,nullptr,texture.GetAddressOf()));
    require(device->CreateRenderTargetView(texture.Get(),nullptr,target.GetAddressOf()));
    desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    require(device->CreateTexture2D(&desc,nullptr,staging.GetAddressOf()));
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=TRUE;
    ComPtr<ID3D11RasterizerState> raster;
    require(device->CreateRasterizerState(&rd,raster.GetAddressOf()));
    DeferredRecorder recorder;
    check(!recorder.initialize(device.Get(),2)); // default off
    check(!recorder.initialize_correctness_fixture(device.Get(),max_record_lanes+1));
    check(recorder.initialize_correctness_fixture(device.Get(),2));
    std::wcout<<describe_deferred_device(recorder.info())<<L"\n";
    const auto plan=plan_recording(2,1,2);
    DeferredMetrics metrics;
    bool current=true;
    auto valid=[&]() noexcept {return current;};
    auto dispatch=[](std::size_t n, auto callback) {
        check(n==2);
        // Two independently owned lanes; completion order deliberately reversed.
        std::thread worker([&]{callback(1,1);});
        worker.join();
        callback(0,0);
    };
    const D3D11_VIEWPORT viewport{0,0,8,8,0,1};
    const D3D11_VIEWPORT sentinel{1,2,3,4,0,1};
    immediate->RSSetViewports(1,&sentinel);
    auto record=[&](ID3D11DeviceContext* ctx,RecordChunk chunk) {
        ID3D11RenderTargetView* rtv=target.Get();
        ctx->OMSetRenderTargets(1,&rtv,nullptr);
        ctx->RSSetViewports(1,&viewport);
        ctx->RSSetState(raster.Get());
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs.Get(),nullptr,0);
        ctx->PSSetShader(chunk.begin==0?red.Get():green.Get(),nullptr,0);
        ctx->Draw(3,0);
        return true;
    };
    const float black[]{0,0,0,1};
    auto pixel=[&](unsigned char r,unsigned char g) {
        immediate->CopyResource(staging.Get(),texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        require(immediate->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped));
        const auto* p=static_cast<const unsigned char*>(mapped.pData)+4*mapped.RowPitch+16;
        bool equal=p[0]==r&&p[1]==g&&p[2]==0;
        immediate->Unmap(staging.Get(),0);
        check(equal);
    };
    for (int i=0;i<3;++i) {
        immediate->ClearRenderTargetView(target.Get(),black);
        check(recorder.run(immediate.Get(),plan,{},dispatch,record,valid,metrics)==RecordResult::submitted);
        check(metrics.submitted_lists==2 && metrics.submitted_packets==2);
        pixel(0,255); // red then green, not worker completion order
        UINT count=1; D3D11_VIEWPORT after{};
        immediate->RSGetViewports(&count,&after);
        check(count==1 && after.TopLeftX==1 && after.TopLeftY==2 && after.Width==3 && after.Height==4);
    }
    immediate->ClearRenderTargetView(target.Get(),black);
    auto failed=[&](ID3D11DeviceContext* ctx,RecordChunk chunk) {
        record(ctx,chunk); return chunk.begin==0;
    };
    check(recorder.run(immediate.Get(),plan,{},dispatch,failed,valid,metrics)==RecordResult::serial_fallback);
    check(metrics.submitted_lists==0 && metrics.submitted_packets==0);
    pixel(0,0); // no partially recorded pass executed
    // Simulate the owner rejecting the generation after the join.
    auto stale=[&](std::size_t n, auto cb){dispatch(n,cb);current=false;};
    check(recorder.run(immediate.Get(),plan,{},stale,record,valid,metrics)==RecordResult::stale);
    check(metrics.submitted_lists==0);pixel(0,0);
    current=true;
    std::stop_source stop;stop.request_stop();
    check(recorder.run(immediate.Get(),plan,stop.get_token(),dispatch,record,valid,metrics)==RecordResult::stale);
    check(recorder.reset());
    check(recorder.run(immediate.Get(),plan,{},dispatch,record,valid,metrics)==RecordResult::serial_fallback);
    for(UINT64 i=0;i<info->GetNumStoredMessagesAllowedByRetrievalFilter();++i) {
        SIZE_T bytes=0;require(info->GetMessage(i,nullptr,&bytes));
        std::vector<std::max_align_t> storage((bytes+sizeof(std::max_align_t)-1)/sizeof(std::max_align_t));
        auto* message=reinterpret_cast<D3D11_MESSAGE*>(storage.data());
        require(info->GetMessage(i,message,&bytes));
        if(message->Severity==D3D11_MESSAGE_SEVERITY_ERROR || message->Severity==D3D11_MESSAGE_SEVERITY_CORRUPTION) {
            std::cerr<<message->pDescription<<"\n";return 1;
        }
    }
    std::cout<<"WARP deferred fixture passed (correctness only)\n";
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<"\n";return 1;}
