#include "meadow.h"
#include "textures.h"
#include "trees.h"
#include <numeric>
#include <windows.h>
#include <wrl/client.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <DirectXMath.h>
#include <filesystem>
#include <array>
#include <deque>
#include <algorithm>
#include <random>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
using Microsoft::WRL::ComPtr;
using namespace DirectX;
namespace fs=std::filesystem;
template<class T> using Ptr=ComPtr<T>;
const char* names[]={"cross cards + mask","trimmed mesh + mask","solid mesh + albedo","solid mesh + biome"};
void check(HRESULT r,const char* op) {
    if(FAILED(r)) { std::ostringstream msg; msg<<op<<" HRESULT 0x"<<std::hex<<uint32_t(r); throw std::runtime_error(msg.str()); }
}
struct Camera { float x=0,y=1.45f,z=-2.5f,yaw=0,pitch=-.14f; };
struct Frame { XMFLOAT4X4 vp; XMFLOAT4 eye,forward,right,up; int view; UINT first,count;float grassDistance; };
struct Samples { double pre,gb,total,compute,endToEnd; };
struct Slot { Ptr<ID3D11Query> range,ts[4]; int key; bool pre,dispatch; };
struct GpuMesh { Ptr<ID3D11Buffer> verts,idx; UINT count; };
struct Settings {
    int mode=0;
    bool pre=false,preOnly=false,compressed=false,coverageMip=false;
    int path=-1; // -1 legacy IA, 0 direct SRV, 1 frustum cull, 2 cull + local sort
    bool operator==(const Settings&) const = default;
    const char* alphaPass() const {
        if(mode>=2)return "none";
        if(!pre)return "base";
        return preOnly?"pre_only":"both";
    }
};
std::vector<Settings> benchmarkCases() {
    std::vector<Settings> cases;
    for(int mode=0;mode<4;++mode)for(bool compressed:{false,true}){
        for(int mip=0;mip<(mode<2?2:1);++mip){
            cases.push_back({mode,false,false,compressed,bool(mip)});
            cases.push_back({mode,true,false,compressed,bool(mip)});
            if(mode<2)cases.push_back({mode,true,true,compressed,bool(mip)});
        }
    }
    return cases;
}
const char* pathName(int path) {
    constexpr const char* paths[]={"legacy","direct","cull","cull_sort64"};
    return paths[path+1];
}
struct InstanceRecord {
    Instance transform;
    float reserved[2];
    XMFLOAT4 sphere;
};
static_assert(sizeof(InstanceRecord)==48);
std::vector<Settings> sortCases() {
    std::vector<Settings> cases;
    for(int mode=0;mode<4;++mode)for(bool pre:{false,true})for(int path=0;path<=2;++path)
        cases.push_back({mode,pre,pre && mode<2,true,mode<2,path});
    return cases;
}
struct App : Settings {
    UINT width=1280,height=720;
    HWND window{}; bool reverseOrder=false,capture=false,warp=false,batch=false,bench=false,running=true;
    int view=0,block=0,phase=0;
    ULONGLONG fpsStart=0;
    unsigned framesSinceRefresh=0;
    double fps=0;
    std::vector<Settings> cases=benchmarkCases();
    bool sortExperiment=false,shuffled=false;
    UINT grassDistance=0;
    float farPlane() const {return grassDistance?240.f:140.f;}
    UINT first=0,rangeCount=UINT_MAX;
    int inputOrder() const { return shuffled?2:int(reverseOrder); }
    Ptr<ID3D11ComputeShader> cullCS[2];
    Ptr<ID3D11VertexShader> rangeVS[2];
    Ptr<ID3D11InputLayout> rangeLayout;
    Ptr<ID3D11ShaderResourceView> recordSRV[3],idSRV;
    Ptr<ID3D11UnorderedAccessView> idUAV,argsUAV;
    Ptr<ID3D11Buffer> ids,args,resetArgs[3];
    std::array<std::vector<InstanceRecord>,3> cpuRecords;
    void initSort(Meadow& meadow,const D3D11_INPUT_ELEMENT_DESC* elems);
    void dispatchCull(int meshIndex);
    bool trees=true;
    Ptr<ID3D11Buffer> treeVertices;
    Ptr<ID3D11VertexShader> treeVS;
    Ptr<ID3D11PixelShader> treePS;
    Ptr<ID3D11InputLayout> treeLayout;
    UINT treeVertexCount{};
    Camera camera;
    fs::path shader,csv="grass-results.csv";
    Ptr<ID3D11Device> dev; Ptr<ID3D11DeviceContext> ctx; Ptr<IDXGISwapChain> swap;
    Ptr<ID3D11RenderTargetView> back,rt[2]; Ptr<ID3D11DepthStencilView> depth;
    Ptr<ID3D11ShaderResourceView> srv[6],compressedAssets[3]; Ptr<ID3D11SamplerState> sampler;
    Ptr<ID3D11DepthStencilState> write,equal,off;
    Ptr<ID3D11InputLayout> layout; Ptr<ID3D11RasterizerState> raster;
    Ptr<ID3D11VertexShader> vs,screen; Ptr<ID3D11PixelShader> ps[4],maskedMip,cut[2],resolve;
    Ptr<ID3D11Buffer> frame,instances[2]; GpuMesh mesh[3]; UINT instanceCount{};
    std::array<Slot,8> slots; std::deque<int> pending,freeSlots;
    std::vector<std::vector<Samples>> results{cases.size()};
    std::vector<Samples> recent;
    std::vector<int> order; std::wstring adapter;
    void init();
    void render(int slot);
    void collect(bool wait);
    void start();
    void step();
    void report();
    void title();
    void input(WPARAM key);
    Ptr<ID3DBlob> compile(const char* entry,const char* target,const D3D_SHADER_MACRO* defs=nullptr) {
        Ptr<ID3DBlob> blob,errors;
        HRESULT hr=D3DCompileFromFile(shader.c_str(),defs,nullptr,entry,target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&blob,&errors);
        if(errors) std::cerr<<static_cast<const char*>(errors->GetBufferPointer());
        check(hr,entry); return blob;
    }
    Ptr<ID3D11Buffer> buffer(UINT bind,UINT bytes,const void* data) {
        D3D11_BUFFER_DESC d{}; d.BindFlags=bind; d.ByteWidth=bytes;
        d.Usage=data?D3D11_USAGE_IMMUTABLE:D3D11_USAGE_DEFAULT;
        D3D11_SUBRESOURCE_DATA sub{data,0,0}; Ptr<ID3D11Buffer> out;
        check(dev->CreateBuffer(&d,data?&sub:nullptr,&out),"buffer"); return out;
    }
};
void App::init() {
    DXGI_SWAP_CHAIN_DESC sc{}; sc.BufferDesc.Width=width; sc.BufferDesc.Height=height;
    sc.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM; sc.SampleDesc.Count=1;
    sc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT; sc.BufferCount=2; sc.Windowed=TRUE; sc.OutputWindow=window;
    D3D_FEATURE_LEVEL fl=D3D_FEATURE_LEVEL_11_0;
    check(D3D11CreateDeviceAndSwapChain(nullptr,warp?D3D_DRIVER_TYPE_WARP:D3D_DRIVER_TYPE_HARDWARE,nullptr,0,&fl,1,
        D3D11_SDK_VERSION,&sc,&swap,&dev,nullptr,&ctx),"D3D11 device");
    Ptr<IDXGIDevice> dx; Ptr<IDXGIAdapter> gpu; check(dev.As(&dx),"DXGI"); check(dx->GetAdapter(&gpu),"adapter");
    DXGI_ADAPTER_DESC info{}; check(gpu->GetDesc(&info),"adapter name"); adapter=info.Description;
    Ptr<ID3D11Texture2D> tex; check(swap->GetBuffer(0,IID_PPV_ARGS(&tex)),"backbuffer");
    check(dev->CreateRenderTargetView(tex.Get(),nullptr,&back),"backbuffer RTV");
    D3D11_TEXTURE2D_DESC td{}; td.Width=width;td.Height=height;td.ArraySize=1;td.MipLevels=1;td.SampleDesc.Count=1;
    td.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
    for(int i=0;i<2;++i) {
        td.Format=i?DXGI_FORMAT_R10G10B10A2_UNORM:DXGI_FORMAT_R8G8B8A8_UNORM;
        check(dev->CreateTexture2D(&td,nullptr,tex.ReleaseAndGetAddressOf()),"G-buffer");
        check(dev->CreateRenderTargetView(tex.Get(),nullptr,&rt[i]),"G-buffer RTV");
        check(dev->CreateShaderResourceView(tex.Get(),nullptr,&srv[i+3]),"G-buffer SRV");
    }
    td.BindFlags=D3D11_BIND_DEPTH_STENCIL|D3D11_BIND_SHADER_RESOURCE;td.Format=DXGI_FORMAT_R32_TYPELESS;
    check(dev->CreateTexture2D(&td,nullptr,tex.ReleaseAndGetAddressOf()),"depth");
    D3D11_DEPTH_STENCIL_VIEW_DESC dd{}; dd.Format=DXGI_FORMAT_D32_FLOAT;dd.ViewDimension=D3D11_DSV_DIMENSION_TEXTURE2D;
    check(dev->CreateDepthStencilView(tex.Get(),&dd,&depth),"DSV");
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};sd.Format=DXGI_FORMAT_R32_FLOAT;sd.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;sd.Texture2D.MipLevels=1;
    check(dev->CreateShaderResourceView(tex.Get(),&sd,&srv[5]),"depth SRV");
    Meadow meadow(grassDistance!=0);
    for(int i=0;i<3;++i) {
        auto& m=meadow.meshes[i];mesh[i].count=UINT(m.indices.size());
        mesh[i].verts=buffer(D3D11_BIND_VERTEX_BUFFER,UINT(m.vertices.size()*sizeof(Vertex)),m.vertices.data());
        mesh[i].idx=buffer(D3D11_BIND_INDEX_BUFFER,mesh[i].count*sizeof(uint16_t),m.indices.data());
        int size=i==2?Meadow::biomeSize:Meadow::atlasSize;
        const auto& source=i==0?meadow.mask:i==1?meadow.albedo:meadow.biome;
        for(bool bc:{false,true}){
            auto levels=makeLevels(source,size,i==0,bc);
            std::vector<D3D11_SUBRESOURCE_DATA> data;
            for(auto& level:levels)data.push_back({level.data.data(),level.pitch,0});
            D3D11_TEXTURE2D_DESC asset{};
            asset.Width=asset.Height=size;asset.ArraySize=1;asset.SampleDesc.Count=1;
            asset.Format=bc?(i?DXGI_FORMAT_BC7_UNORM:DXGI_FORMAT_BC4_UNORM)
                           :(i?DXGI_FORMAT_R8G8B8A8_UNORM:DXGI_FORMAT_R8_UNORM);
            asset.MipLevels=UINT(data.size());asset.Usage=D3D11_USAGE_IMMUTABLE;
            asset.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            check(dev->CreateTexture2D(&asset,data.data(),tex.ReleaseAndGetAddressOf()),"asset");
            auto& resource=bc?compressedAssets[i]:srv[i];
            check(dev->CreateShaderResourceView(tex.Get(),nullptr,&resource),"asset SRV");
        }
    }
    instanceCount=UINT(meadow.instances.size());
    for(auto& vb:instances) {
        vb=buffer(D3D11_BIND_VERTEX_BUFFER,instanceCount*sizeof(Instance),meadow.instances.data());
        std::reverse(meadow.instances.begin(),meadow.instances.end());
    }
    frame=buffer(D3D11_BIND_CONSTANT_BUFFER,sizeof(Frame),nullptr);
    auto blob=compile("GrassVS","vs_5_0");
    check(dev->CreateVertexShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&vs),"grass VS");
    D3D11_INPUT_ELEMENT_DESC elems[]={
        {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
        {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,12,D3D11_INPUT_PER_VERTEX_DATA,0},
        {"NORMAL",0,DXGI_FORMAT_R32G32_FLOAT,0,20,D3D11_INPUT_PER_VERTEX_DATA,0},
        {"INSTANCE",0,DXGI_FORMAT_R32G32B32A32_FLOAT,1,0,D3D11_INPUT_PER_INSTANCE_DATA,1},
        {"INSTANCE",1,DXGI_FORMAT_R32G32_FLOAT,1,16,D3D11_INPUT_PER_INSTANCE_DATA,1}};
    check(dev->CreateInputLayout(elems,5,blob->GetBufferPointer(),blob->GetBufferSize(),&layout),"input layout");
    auto treesMesh=makeMeadowTrees();
    treeVertexCount=UINT(treesMesh.size());
    treeVertices=buffer(D3D11_BIND_VERTEX_BUFFER,treeVertexCount*sizeof(TreeVertex),treesMesh.data());
    blob=compile("TreeVS","vs_5_0");
    check(dev->CreateVertexShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&treeVS),"tree VS");
    D3D11_INPUT_ELEMENT_DESC treeElems[]={
        {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
        {"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,0,12,D3D11_INPUT_PER_VERTEX_DATA,0},
        {"COLOR",0,DXGI_FORMAT_R32G32B32_FLOAT,0,24,D3D11_INPUT_PER_VERTEX_DATA,0}};
    check(dev->CreateInputLayout(treeElems,3,blob->GetBufferPointer(),blob->GetBufferSize(),&treeLayout),"tree layout");
    if(sortExperiment)initSort(meadow,elems);
    blob=compile("ScreenVS","vs_5_0"); check(dev->CreateVertexShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&screen),"screen VS");
    auto pixel=[&](const char* entry,const char* define,Ptr<ID3D11PixelShader>& out,const char* second=nullptr) {
        D3D_SHADER_MACRO macros[]={{define,"1"},{second,"1"},{nullptr,nullptr}};
        auto b=compile(entry,"ps_5_0",define?macros:nullptr);
        check(dev->CreatePixelShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&out),"pixel shader");
    };
    pixel("TreePS",nullptr,treePS);
    pixel("Material","MASKED",ps[0]);ps[1]=ps[0];pixel("Material",nullptr,ps[2]);pixel("Material","BIOME",ps[3]);
    pixel("Material","MASKED",maskedMip,"COVERAGE_MIP");
    pixel("CutDepth",nullptr,cut[0]);pixel("CutDepth","COVERAGE_MIP",cut[1]);pixel("Resolve",nullptr,resolve);
    D3D11_DEPTH_STENCIL_DESC ds{};ds.DepthEnable=TRUE;ds.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;ds.DepthFunc=D3D11_COMPARISON_LESS;
    check(dev->CreateDepthStencilState(&ds,&write),"depth write");
    ds.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;ds.DepthFunc=D3D11_COMPARISON_EQUAL;
    check(dev->CreateDepthStencilState(&ds,&equal),"depth equal");ds.DepthEnable=FALSE;
    check(dev->CreateDepthStencilState(&ds,&off),"depth off");
    D3D11_RASTERIZER_DESC rs{};rs.CullMode=D3D11_CULL_NONE;rs.FillMode=D3D11_FILL_SOLID;rs.DepthClipEnable=TRUE;
    check(dev->CreateRasterizerState(&rs,&raster),"raster");
    D3D11_SAMPLER_DESC sm{};sm.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sm.AddressU=sm.AddressV=sm.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sm.MaxLOD=D3D11_FLOAT32_MAX;sm.ComparisonFunc=D3D11_COMPARISON_ALWAYS;
    check(dev->CreateSamplerState(&sm,&sampler),"sampler");
    for(int i=0;i<int(slots.size());++i) {
        D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT,0};check(dev->CreateQuery(&q,&slots[i].range),"clock");
        q.Query=D3D11_QUERY_TIMESTAMP;for(auto& stamp:slots[i].ts) check(dev->CreateQuery(&q,&stamp),"timestamp");freeSlots.push_back(i);
    }
}
void App::initSort(Meadow& meadow,const D3D11_INPUT_ELEMENT_DESC* elems) {
    if(first>instanceCount)throw std::runtime_error("Range starts beyond instance buffer");
    if(rangeCount==UINT_MAX)rangeCount=instanceCount-first;
    if(rangeCount>instanceCount-first)throw std::runtime_error("Range exceeds instance buffer");
    cases=sortCases();
    if(grassDistance)std::erase_if(cases,[](const Settings& c){return c.path==0;});
    results.resize(cases.size());
    static_cast<Settings&>(*this)=cases[1];
    for(auto i:meadow.instances){
        // All generated tufts fit in radius .30 around local (0,.205,0).
        cpuRecords[0].push_back({i,{0,0},{i.x,.205f*i.scale,i.z,.30f*i.scale}});
    }
    cpuRecords[1].assign(cpuRecords[0].rbegin(),cpuRecords[0].rend());
    cpuRecords[2]=cpuRecords[0];
    std::mt19937 rng(371);std::shuffle(cpuRecords[2].begin(),cpuRecords[2].end(),rng);
    for(int o=0;o<3;++o){
        D3D11_BUFFER_DESC d{};d.ByteWidth=instanceCount*sizeof(InstanceRecord);
        d.Usage=D3D11_USAGE_IMMUTABLE;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;d.StructureByteStride=sizeof(InstanceRecord);
        D3D11_SUBRESOURCE_DATA data{cpuRecords[o].data(),0,0};Ptr<ID3D11Buffer> b;
        check(dev->CreateBuffer(&d,&data,&b),"instance records");
        check(dev->CreateShaderResourceView(b.Get(),nullptr,&recordSRV[o]),"instance SRV");
    }
    ids=buffer(D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS,instanceCount*4,nullptr);
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};sd.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;
    sd.Format=DXGI_FORMAT_R32_UINT;sd.Buffer.NumElements=instanceCount;
    check(dev->CreateShaderResourceView(ids.Get(),&sd,&idSRV),"visible IDs SRV");
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};ud.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;
    ud.Format=DXGI_FORMAT_R32_UINT;ud.Buffer.NumElements=instanceCount;
    check(dev->CreateUnorderedAccessView(ids.Get(),&ud,&idUAV),"visible IDs UAV");
    D3D11_BUFFER_DESC ad{};ad.ByteWidth=20;ad.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
    ad.MiscFlags=D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS|D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    check(dev->CreateBuffer(&ad,nullptr,&args),"indirect args");
    ud.Format=DXGI_FORMAT_R32_TYPELESS;ud.Buffer.NumElements=5;ud.Buffer.Flags=D3D11_BUFFER_UAV_FLAG_RAW;
    check(dev->CreateUnorderedAccessView(args.Get(),&ud,&argsUAV),"args UAV");
    for(int i=0;i<3;++i){
        UINT initial[]={mesh[i].count,0,0,0,0};
        resetArgs[i]=buffer(D3D11_BIND_VERTEX_BUFFER,sizeof(initial),initial);
    }
    for(int i=0;i<2;++i){
        D3D_SHADER_MACRO csDefs[]={{"RANGE_COMPUTE","1"},{i?"LOCAL_SORT":nullptr,"1"},{nullptr,nullptr}};
        auto b=compile("RangeCS","cs_5_0",csDefs);
        check(dev->CreateComputeShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&cullCS[i]),"range CS");
        D3D_SHADER_MACRO vsDefs[]={{"USE_IDS","1"},{nullptr,nullptr}};
        b=compile("RangeVS","vs_5_0",i?vsDefs:nullptr);
        check(dev->CreateVertexShader(b->GetBufferPointer(),b->GetBufferSize(),nullptr,&rangeVS[i]),"range VS");
        if(!i)check(dev->CreateInputLayout(elems,3,b->GetBufferPointer(),b->GetBufferSize(),&rangeLayout),"range layout");
    }
}
void App::dispatchCull(int meshIndex) {
    ID3D11ShaderResourceView* empty=nullptr;
    ctx->VSSetShaderResources(7,1,&empty);
    ctx->CopyResource(args.Get(),resetArgs[meshIndex].Get());
    ctx->CSSetConstantBuffers(0,1,frame.GetAddressOf());
    ctx->CSSetShaderResources(6,1,recordSRV[inputOrder()].GetAddressOf());
    ID3D11UnorderedAccessView* outputs[]={idUAV.Get(),argsUAV.Get()};
    ctx->CSSetUnorderedAccessViews(0,2,outputs,nullptr);
    ctx->CSSetShader(cullCS[path==2].Get(),nullptr,0);
    if(rangeCount)ctx->Dispatch((rangeCount+63)/64,1,1);
    ID3D11UnorderedAccessView* unbind[2]{};
    ctx->CSSetUnorderedAccessViews(0,2,unbind,nullptr);
}
void App::render(int slot) {
    Frame f{};f.view=view;f.first=first;f.count=rangeCount;f.grassDistance=float(grassDistance);
    auto eye=XMVectorSet(camera.x,camera.y,camera.z,1);
    auto dir=XMVectorSet(sinf(camera.yaw)*cosf(camera.pitch),sinf(camera.pitch),cosf(camera.yaw)*cosf(camera.pitch),0);
    auto up=XMVectorSet(0,1,0,0), right=XMVector3Normalize(XMVector3Cross(up,dir));
    float aspect=float(width)/height, tanHalf=tanf(XM_PI/6);
    XMStoreFloat4(&f.eye,eye);XMStoreFloat4(&f.forward,dir);f.forward.w=farPlane();XMStoreFloat4(&f.right,XMVectorScale(right,aspect*tanHalf));
    XMStoreFloat4(&f.up,XMVectorScale(XMVector3Cross(dir,right),tanHalf));
    XMStoreFloat4x4(&f.vp,XMMatrixLookToLH(eye,dir,up)*XMMatrixPerspectiveFovLH(XM_PI/3,aspect,.1f,farPlane()));
    ctx->UpdateSubresource(frame.Get(),0,nullptr,&f,0,0);
    ID3D11ShaderResourceView* nulls[3]{};ctx->PSSetShaderResources(3,3,nulls);
    float zero[4]{};for(auto& r:rt)ctx->ClearRenderTargetView(r.Get(),zero);
    ctx->ClearDepthStencilView(depth.Get(),D3D11_CLEAR_DEPTH,1,0);
    D3D11_VIEWPORT vp{0,0,float(width),float(height),0,1};ctx->RSSetViewports(1,&vp);ctx->RSSetState(raster.Get());
    ctx->VSSetConstantBuffers(0,1,frame.GetAddressOf());ctx->PSSetConstantBuffers(0,1,frame.GetAddressOf());
    ID3D11RenderTargetView* targets[]={rt[0].Get(),rt[1].Get()};
    if(trees){
        UINT treeStride=sizeof(TreeVertex),offset=0;
        ctx->OMSetRenderTargets(2,targets,depth.Get());ctx->OMSetDepthStencilState(write.Get(),0);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->IASetInputLayout(treeLayout.Get());ctx->IASetVertexBuffers(0,1,treeVertices.GetAddressOf(),&treeStride,&offset);
        ctx->VSSetShader(treeVS.Get(),nullptr,0);ctx->PSSetShader(treePS.Get(),nullptr,0);
        ctx->Draw(treeVertexCount,0);
    }
    auto* textures=compressed?compressedAssets:srv;
    ID3D11ShaderResourceView* assets[]={textures[0].Get(),textures[1].Get(),textures[2].Get()};ctx->PSSetShaderResources(0,3,assets);
    ctx->PSSetSamplers(0,1,sampler.GetAddressOf());
    auto& m=mesh[std::min(mode,2)];ID3D11Buffer* vb[]={m.verts.Get(),instances[reverseOrder].Get()};
    UINT stride[]={sizeof(Vertex),sizeof(Instance)},offset[]={0,0};
    ctx->IASetVertexBuffers(0,2,vb,stride,offset);ctx->IASetIndexBuffer(m.idx.Get(),DXGI_FORMAT_R16_UINT,0);
    ctx->IASetInputLayout(layout.Get());ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs.Get(),nullptr,0);
    auto stamp=[&](int n){if(slot>=0)ctx->End(slots[slot].ts[n].Get());};
    if(slot>=0)ctx->Begin(slots[slot].range.Get());
    if(path>=0){
        if(path>0){
            stamp(3);
            dispatchCull(std::min(mode,2));
        }
        ctx->VSSetShaderResources(6,1,recordSRV[inputOrder()].GetAddressOf());
        if(path>0)ctx->VSSetShaderResources(7,1,idSRV.GetAddressOf());
        ctx->IASetInputLayout(rangeLayout.Get());ctx->VSSetShader(rangeVS[path>0].Get(),nullptr,0);
    }
    auto draw=[&](){
        if(path>0)ctx->DrawIndexedInstancedIndirect(args.Get(),0);
        else ctx->DrawIndexedInstanced(m.count,path==0?rangeCount:instanceCount,0,0,0);
    };
    if(pre) {
        ctx->OMSetRenderTargets(0,nullptr,depth.Get());ctx->OMSetDepthStencilState(write.Get(),0);
        ctx->PSSetShader(mode<2?cut[coverageMip].Get():nullptr,nullptr,0);
        stamp(0);draw();stamp(1);
    }
    ctx->OMSetRenderTargets(2,targets,depth.Get());
    ctx->OMSetDepthStencilState(pre?equal.Get():write.Get(),0);auto* material=ps[mode].Get();
    if(mode<2) {
        if(pre && preOnly)material=ps[2].Get(); // Albedo variant without MASKED.
        else if(coverageMip)material=maskedMip.Get();
    }
    ctx->PSSetShader(material,nullptr,0);
    if(!pre)stamp(0);
    draw();stamp(2);
    if(slot>=0)ctx->End(slots[slot].range.Get());
    ctx->OMSetRenderTargets(1,back.GetAddressOf(),nullptr);ctx->OMSetDepthStencilState(off.Get(),0);
    ID3D11ShaderResourceView* gb[]={srv[3].Get(),srv[4].Get(),srv[5].Get()};ctx->PSSetShaderResources(3,3,gb);
    ctx->IASetInputLayout(nullptr);ctx->VSSetShader(screen.Get(),nullptr,0);ctx->PSSetShader(resolve.Get(),nullptr,0);
    ctx->Draw(3,0);if(!capture)check(swap->Present(0,0),"Present");
}
void App::collect(bool wait) {
    if(wait && !pending.empty())ctx->Flush();
    while(!pending.empty()) {
        int id=pending.front();auto& s=slots[id]; D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
        HRESULT hr=ctx->GetData(s.range.Get(),&clock,sizeof(clock),D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if(hr==S_FALSE){if(!wait)break;Sleep(1);continue;}check(hr,"read clock");
        if(!clock.Disjoint && clock.Frequency) {
            uint64_t t[4]{};
            for(int i=0;i<4;++i) {
                if(i==3 && !s.dispatch){t[3]=t[0];continue;}
                if(i==1 && !s.pre){t[1]=t[0];continue;}
                do { hr=ctx->GetData(s.ts[i].Get(),&t[i],sizeof(t[i]),0);if(hr==S_FALSE)Sleep(0); } while(hr==S_FALSE);
                check(hr,"read timestamp");
            }
            double ms=1000./clock.Frequency;
            Samples value{(t[1]-t[0])*ms,(t[2]-t[1])*ms,(t[2]-t[0])*ms,(t[0]-t[3])*ms,(t[2]-t[3])*ms};
            if(bench) results[s.key].push_back(value);
            else {
                recent.push_back(value);if(recent.size()>60)recent.erase(recent.begin());
            }
        }
        pending.pop_front();freeSlots.push_back(id);
    }
}
double percentile(const std::vector<Samples>& v,double Samples::*field,double p) {
    if(v.empty())return 0;
    std::vector<double> sorted;for(auto& s:v)sorted.push_back(s.*field);
    std::sort(sorted.begin(),sorted.end());return sorted[size_t(std::ceil(sorted.size()*p))-1];
}
void App::start() {
    collect(true);for(auto& v:results)v.clear();order.clear();
    std::mt19937 rng(8723);
    for(int r=0;r<(sortExperiment && !grassDistance?9:3);++r) {
        std::vector<int> keys(cases.size());std::iota(keys.begin(),keys.end(),0);std::shuffle(keys.begin(),keys.end(),rng);
        order.insert(order.end(),keys.begin(),keys.end());
    }
    block=phase=0;bench=true;recent.clear();
}
std::vector<UINT> readWords(App& a,ID3D11Buffer* src) {
    D3D11_BUFFER_DESC d{};src->GetDesc(&d);
    d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.MiscFlags=0;d.StructureByteStride=0;
    d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;Ptr<ID3D11Buffer> staging;
    check(a.dev->CreateBuffer(&d,nullptr,&staging),"buffer readback");
    a.ctx->CopyResource(staging.Get(),src);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    check(a.ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped),"map buffer");
    std::vector<UINT> words(d.ByteWidth/sizeof(UINT));
    memcpy(words.data(),mapped.pData,d.ByteWidth);a.ctx->Unmap(staging.Get(),0);
    return words;
}
void App::report() {
    // The camera, range and bounds are fixed across this run. All indirect
    // cases use the same visible set. Read the last args only after timing.
    UINT visible=sortExperiment?readWords(*this,args.Get())[1]:instanceCount;
    std::ofstream out(csv);if(!out)throw std::runtime_error("Cannot write CSV");
    out<<"adapter,width,height,camera_x,camera_y,camera_z,yaw,pitch,instance_order,mode,prepass,alpha_test_pass,texture_format,mask_lod,instances,triangles_per_pass,valid_samples,pre_p50_ms,gbuffer_p50_ms,grass_p50_ms,grass_p95_ms";
    if(sortExperiment)out<<",path,first_id,range_count,draw_instances,cs_p50_ms,end_to_end_p50_ms,end_to_end_p95_ms";
    out<<",scene,grass_distance_m\n";
    for(size_t k=0;k<cases.size();++k) {
        const auto& c=cases[k];
        auto& v=results[k];if(v.empty())throw std::runtime_error("No valid timestamps for a benchmark case");
        out<<std::quoted(fs::path(adapter).string())<<','<<width<<','<<height<<','<<camera.x<<','<<camera.y<<','<<camera.z<<','<<camera.yaw<<','<<camera.pitch<<','
           <<(shuffled?"shuffled":reverseOrder?"reverse":"forward")<<','<<names[c.mode]<<','<<c.pre<<','<<c.alphaPass()<<','<<(c.compressed?"bc":"raw")<<','
           <<(c.mode>=2?"na":c.coverageMip?"coverage_mip":"lod0")<<','<<instanceCount<<','<<(c.path<0?instanceCount:c.path==0?rangeCount:visible)*mesh[std::min(c.mode,2)].count/3<<','<<v.size()<<','
           <<percentile(v,&Samples::pre,.5)<<','<<percentile(v,&Samples::gb,.5)<<','<<percentile(v,&Samples::total,.5)<<','<<percentile(v,&Samples::total,.95);
        if(sortExperiment)out<<','<<pathName(c.path)<<','<<first<<','<<rangeCount<<','<<(c.path==0?rangeCount:visible)<<','<<percentile(v,&Samples::compute,.5)<<','<<percentile(v,&Samples::endToEnd,.5)<<','<<percentile(v,&Samples::endToEnd,.95);
        out<<','<<(trees?"trees":"grass_only")<<','<<grassDistance<<'\n';
    }
    out.close();if(!out)throw std::runtime_error("CSV write failed");
    std::cout<<"Saved "<<fs::absolute(csv)<<std::endl;
}
void App::title() {
    std::wostringstream t;t<<L"Grass "<<width<<L"x"<<height;
    if(fps>0)t<<L" | "<<std::fixed<<std::setprecision(1)<<fps<<L" FPS";
    if(!bench && !recent.empty())t<<std::setprecision(2)<<std::fixed<<L" | grass "<<percentile(recent,&Samples::endToEnd,.5)<<L" ms";
    t<<L" | "<<names[mode]<<L" | Z prepass "<<(pre?L"ON":L"OFF");
    t<<(trees?L" | trees":L" | grass only");
    t<<(shuffled?L" | shuffled":reverseOrder?L" | reverse":L" | forward");
    t<<L" | "<<(compressed?L"BC":L"raw");
    if(sortExperiment)t<<L" | "<<pathName(path)<<L" [G]";
    if(mode<2)t<<L" | clip "<<alphaPass()<<L" | "<<(coverageMip?L"coverage mip":L"LOD0");
    if(grassDistance)t<<L" | "<<grassDistance<<L" m";
    if(bench)t<<L" | benchmark "<<block+1<<L"/"<<order.size();
    else {
        t<<L" | 1-4 mode  P prepass  T clip  C format  M mip  B bench";
    }
    SetWindowTextW(window,t.str().c_str());
}
void App::step() {
    if(bench)static_cast<Settings&>(*this)=cases[order[block]];
    collect(false);
    bool sample=!bench || phase>=8;
    int slot=-1;
    if(sample){
        if(freeSlots.empty())collect(true);
        slot=freeSlots.front();freeSlots.pop_front();slots[slot].key=bench?order[block]:0;
        slots[slot].dispatch=path>0;slots[slot].pre=pre;
    }
    render(slot);if(slot>=0)pending.push_back(slot);
    if(bench && ++phase==24) {
        phase=0;++block;
        if(block==int(order.size())) {
            collect(true);report();bench=false;if(batch)running=false;
        }
    }
    ++framesSinceRefresh;
    const auto now=GetTickCount64();
    const auto elapsed=now-fpsStart;
    if(elapsed>=500){
        fps=1000.0*framesSinceRefresh/elapsed;
        fpsStart=now;framesSinceRefresh=0;title();
    }
}
void App::input(WPARAM k) {
    if(k==VK_ESCAPE){running=false;return;}if(bench)return;
    if(k>='1'&&k<='4')mode=int(k-'1');
    else if(k=='P')pre=!pre;
    else if(k=='T' && mode<2 && pre)preOnly=!preOnly;
    else if(k=='G' && sortExperiment)path=(path+1)%3;
    else if(k=='O' && sortExperiment){int next=(inputOrder()+1)%3;reverseOrder=next==1;shuffled=next==2;}
    else if(k=='O')reverseOrder=!reverseOrder;
    else if(k=='C')compressed=!compressed;
    else if(k=='M' && mode<2)coverageMip=!coverageMip;
    else if(k=='F')trees=!trees;
    else if(k=='V')view=(view+1)%4;
    else if(k=='B'){start();return;}
    else if(k=='R')camera={};
    else if(k==VK_LEFT||k==VK_RIGHT)camera.yaw+=(k==VK_LEFT?-.08f:.08f);
    else if(k==VK_UP||k==VK_DOWN)camera.pitch=std::clamp(camera.pitch+(k==VK_UP?.045f:-.045f),-1.4f,1.4f);
    else if(k=='W'||k=='S'||k=='A'||k=='D') {
        float a=camera.yaw+((k=='A'||k=='D')?XM_PIDIV2:0),d=(k=='A'||k=='S')?-.45f:.45f;
        camera.x+=sinf(a)*d;camera.z+=cosf(a)*d;
    } else return;
    if(!pre || mode>=2)preOnly=false;
    if(mode>=2)coverageMip=false;
    collect(true);recent.clear();title();
}
LRESULT CALLBACK proc(HWND w,UINT m,WPARAM k,LPARAM l) {
    auto* app=reinterpret_cast<App*>(GetWindowLongPtrW(w,GWLP_USERDATA));
    // Dispatch key events in the main loop so C++ exceptions never cross Win32.
    if(m==WM_CLOSE && app){app->running=false;return 0;}
    return DefWindowProcW(w,m,k,l);
}
std::vector<uint32_t> readSurface(App& a,ID3D11View* view) {
    Ptr<ID3D11Resource> src;view->GetResource(&src);Ptr<ID3D11Texture2D> tex;check(src.As(&tex),"texture");
    D3D11_TEXTURE2D_DESC d{};tex->GetDesc(&d);d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.MiscFlags=0;
    Ptr<ID3D11Texture2D> dst;check(a.dev->CreateTexture2D(&d,nullptr,&dst),"readback");
    a.ctx->CopyResource(dst.Get(),tex.Get());D3D11_MAPPED_SUBRESOURCE map{};check(a.ctx->Map(dst.Get(),0,D3D11_MAP_READ,0,&map),"map");
    std::vector<uint32_t> pixels(d.Width*d.Height);
    for(UINT y=0;y<d.Height;++y)memcpy(pixels.data()+y*d.Width,(char*)map.pData+y*map.RowPitch,d.Width*4);
    a.ctx->Unmap(dst.Get(),0);return pixels;
}
struct Snapshot {
    std::vector<uint32_t> color,normal,z;
};
Snapshot snapshot(App& a) {
    a.render(-1);
    return {readSurface(a,a.rt[0].Get()),readSurface(a,a.rt[1].Get()),readSurface(a,a.depth.Get())};
}
struct Difference { size_t colors=0,normals=0,depths=0,coverage=0; double rgbMAE=0; };
Difference compare(const Snapshot& a,const Snapshot& b) {
    Difference d;
    size_t shared=0;
    for(size_t i=0;i<a.z.size();++i){
        d.colors+=a.color[i]!=b.color[i];d.normals+=a.normal[i]!=b.normal[i];
        d.depths+=a.z[i]!=b.z[i];d.coverage+=(a.color[i]==0)!=(b.color[i]==0);
        if(a.color[i] && b.color[i]){
            ++shared;
            for(int shift:{0,8,16})d.rgbMAE+=std::abs(int((a.color[i]>>shift)&255)-int((b.color[i]>>shift)&255));
        }
    }
    if(shared)d.rgbMAE/=3*shared;
    return d;
}
void verify(App& a) {
    std::vector<uint32_t> solid;
    for(int m=0;m<4;++m) {
        Snapshot raw[2];
        for(bool bc:{false,true}){
            for(int mip=0;mip<(m<2?2:1);++mip){
                static_cast<Settings&>(a)={m,false,false,bc,bool(mip)};
                auto base=snapshot(a);
                auto covered=std::count_if(base.color.begin(),base.color.end(),[](auto v){return v!=0;});
                std::cout<<names[m]<<" bc "<<bc<<" mip "<<mip<<" covered "<<covered<<std::endl;
                if(covered<a.width*a.height/20 || covered>a.width*a.height*9/10)throw std::runtime_error("Unexpected default-camera coverage");
                if(m==2)solid=base.z;
                if(m==3 && solid!=base.z)throw std::runtime_error("Solid mesh visibility mismatch");
                if(!bc)raw[mip]=base;
                else {
                    auto d=compare(raw[mip],base);
                    std::cout<<"  compression coverage delta "<<d.coverage<<", RGB MAE (byte units) "<<d.rgbMAE<<std::endl;
                    if(d.rgbMAE>5 || (!mip && d.coverage))throw std::runtime_error("Unexpected BC decode discrepancy");
                }
                a.pre=true;
                auto both=snapshot(a);
                auto d=compare(base,both);
                std::cout<<"  prepass delta: coverage "<<d.coverage<<", depth "<<d.depths<<", albedo "<<d.colors<<", normals "<<d.normals<<std::endl;
                const size_t tieTolerance=100ull*a.width*a.height/(1280*720);
                if(d.depths || d.coverage || d.colors>tieTolerance || d.normals>tieTolerance)throw std::runtime_error("Unexpected prepass discrepancy");
                if(m<2){
                    a.preOnly=true;
                    auto single=compare(both,snapshot(a));
                    std::cout<<"  pre_only vs both: coverage "<<single.coverage<<", depth "<<single.depths<<", albedo "<<single.colors<<", normals "<<single.normals<<std::endl;
                    if(single.depths || single.coverage)throw std::runtime_error("Prepass-only visibility mismatch");
                }
            }
        }
    }
}
void verifySort(App& a) {
    auto saved=static_cast<Settings&>(a);
    UINT start=a.first,count=a.rangeCount;
    auto testRange=[&](UINT first,UINT n){
        a.first=first;a.rangeCount=n;
        const auto& records=a.cpuRecords[a.inputOrder()];
        const auto& camera=a.camera;
        float sy=tanf(XM_PI/6),sx=sy*float(a.width)/a.height;
        float cy=cosf(camera.yaw),ry=sinf(camera.yaw),cp=cosf(camera.pitch),rp=sinf(camera.pitch);
        std::vector<bool> expected(n);
        std::vector<float> depths(n);
        for(UINT i=0;i<n;++i){
            auto b=records[first+i].sphere;
            float dx=b.x-camera.x,dy=b.y-camera.y,dz=b.z-camera.z;
            float along=dx*ry+dz*cy;
            float x=dx*cy-dz*ry,y=dy*cp-along*rp,z=(dx*(ry*cp)+dy*rp)+dz*(cy*cp);
            depths[i]=z;
            expected[i]=z+b.w>=.1f && z-b.w<=a.farPlane() &&
                (!a.grassDistance || dx*dx+dz*dz<=float(a.grassDistance*a.grassDistance)) &&
                fabsf(x)<=z*sx+b.w*sqrtf(1+sx*sx) && fabsf(y)<=z*sy+b.w*sqrtf(1+sy*sy);
        }
        UINT visible=UINT(std::count(expected.begin(),expected.end(),true));
        a.path=0;
        auto base=snapshot(a);
        for(int path:{1,2}){
            a.path=path;
            auto delta=compare(base,snapshot(a));
            if(delta.depths || delta.coverage)throw std::runtime_error("Direct and culled visibility differ");
            auto args=readWords(a,a.args.Get()),ids=readWords(a,a.ids.Get());
            if(args[0]!=a.mesh[std::min(a.mode,2)].count || args[1]!=visible || args[2] || args[3] || args[4])
                throw std::runtime_error("Incorrect indirect arguments");
            std::vector<bool> seen(n),visitedGroups((n+63)/64);
            UINT lastGroup=UINT_MAX,last=0;
            for(UINT j=0;j<visible;++j){
                UINT id=ids[j]-first;
                if(id>=n || seen[id])throw std::runtime_error("Invalid or duplicate instance ID");
                seen[id]=true;
                UINT group=id/64;
                if(group!=lastGroup){
                    if(visitedGroups[group])throw std::runtime_error("Group emitted non-contiguous IDs");
                    visitedGroups[group]=true;
                } else if(path==1?id<=last:depths[id]<depths[last]){
                    std::cerr<<std::setprecision(10)<<"group "<<group<<" path "<<path<<" last "<<depths[last]<<" next "<<depths[id]<<std::endl;
                    throw std::runtime_error("Incorrect order within thread group");
                }
                last=id;lastGroup=group;
            }
            if(seen!=expected)throw std::runtime_error("GPU and CPU frustum sets differ");
            std::cout<<pathName(path)<<" range "<<first<<"+"<<n<<" visible "<<visible
                <<" depth/coverage delta 0, color "<<delta.colors<<", normal "<<delta.normals<<std::endl;
        }
    };
    testRange(start,count);
    testRange(317,117); // unaligned first ID and partial final thread group
    testRange(a.instanceCount,0);
    a.first=start;a.rangeCount=count;static_cast<Settings&>(a)=saved;
}
int wmain(int argc,wchar_t** argv) {
    try {
        App a; bool test=false;
        for(int i=1;i<argc;++i){
            std::wstring arg=argv[i];
            if(arg==L"--warp")a.warp=true;
            else if(arg==L"--reverse-order")a.reverseOrder=true;
            else if(arg==L"--instance-sort")a.sortExperiment=true;
            else if(arg==L"--shuffle"){a.sortExperiment=true;a.shuffled=true;}
            else if(arg==L"--range" && i+2<argc){
                a.sortExperiment=true;
                auto parse=[](const wchar_t* text){
                    std::wstring v=text;size_t end=0;auto n=std::stoull(v,&end);
                    if(v.empty()||v[0]==L'-'||end!=v.size()||n>UINT_MAX)throw std::runtime_error("Invalid instance range");
                    return UINT(n);
                };
                a.first=parse(argv[++i]);a.rangeCount=parse(argv[++i]);
            }
            else if(arg==L"--grass-only")a.trees=false;
            else if(arg==L"--grass-distance" && i+1<argc){
                std::wstring value=argv[++i];size_t end=0;
                int meters=std::stoi(value,&end);
                if(end!=value.size() || meters<1 || meters>200)throw std::runtime_error("Grass distance must be 1..200 metres");
                a.grassDistance=UINT(meters);a.sortExperiment=true;
            }
            else if(arg==L"--1440p"){a.width=2560;a.height=1440;}
            else if(arg==L"--benchmark")a.batch=true;
            else if(arg==L"--verify")test=true;
            else if(arg==L"--preview")a.capture=true;
            else if(arg==L"--csv" && i+1<argc)a.csv=argv[++i];
            else throw std::runtime_error("Options: --grass-distance METRES --grass-only --instance-sort --shuffle --range FIRST COUNT --1440p --verify --benchmark --csv FILE --reverse-order --warp --preview");
        }
        wchar_t exe[32768];GetModuleFileNameW(nullptr,exe,32768);a.shader=fs::path(exe).parent_path()/L"grass.hlsl";
        HINSTANCE inst=GetModuleHandleW(nullptr);WNDCLASSW wc{};wc.hInstance=inst;wc.lpszClassName=L"GrassRasterBench";wc.lpfnWndProc=proc;wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
        RegisterClassW(&wc);DWORD style=WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX;RECT rect{0,0,LONG(a.width),LONG(a.height)};AdjustWindowRect(&rect,style,FALSE);
        a.window=CreateWindowW(wc.lpszClassName,L"Grass",style,CW_USEDEFAULT,CW_USEDEFAULT,rect.right-rect.left,rect.bottom-rect.top,nullptr,nullptr,inst,nullptr);
        if(!a.window)throw std::runtime_error("Window creation failed");
        SetWindowLongPtrW(a.window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&a));a.init();
        if(a.capture){
            a.render(-1);auto pix=readSurface(a,a.back.Get());
            std::ofstream img("grass-preview.ppm",std::ios::binary);
            img<<"P6\n"<<a.width<<" "<<a.height<<"\n255\n";
            for(auto p:pix){char rgb[3]={char(p),char(p>>8),char(p>>16)};img.write(rgb,3);}
            img.close();if(!img)throw std::runtime_error("Preview write failed");
            a.capture=false;if(!test && !a.batch)return 0;
        }
        if(test){if(a.sortExperiment)verifySort(a);else verify(a);if(!a.batch)return 0;}
        if(a.batch)a.start();else ShowWindow(a.window,SW_SHOW);
        a.title();
        a.fpsStart=GetTickCount64();
        while(a.running) {
            MSG msg;
            while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){
                if(msg.message==WM_KEYDOWN)a.input(msg.wParam);
                else {TranslateMessage(&msg);DispatchMessageW(&msg);}
            }
            if(a.running)a.step();
        }
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<std::endl;return 1;}
}



