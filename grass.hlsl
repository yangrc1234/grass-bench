cbuffer Frame : register(b0) {
    row_major float4x4 viewProjection;
    float4 camera;
    float4 forward;
    float4 rightRay;
    float4 upRay;
    int viewMode;
    uint firstInstance; uint rangeCount; float grassDistance;
}
Texture2D maskMap : register(t0);
Texture2D colorMap : register(t1);
Texture2D biomeMap : register(t2);
Texture2D gColor : register(t3);
Texture2D gNormal : register(t4);
Texture2D gDepth : register(t5);
SamplerState linearClamp : register(s0);
struct Input {
    float3 pos:POSITION; float2 uv:TEXCOORD0; float2 normal:NORMAL;
    float4 pose:INSTANCE0; float2 appearance:INSTANCE1;
};
struct Surface {
    precise float4 pos:SV_Position; float2 uv:TEXCOORD0; float2 world:TEXCOORD1;
    float3 normal:NORMAL; float tint:COLOR;
};
Surface transformGrass(Input i) {
    Surface o;
    float2x2 rot=float2x2(i.pose.z,-i.pose.w,i.pose.w,i.pose.z);
    o.world=mul(rot,i.pos.xz)*i.appearance.x+i.pose.xy;
    o.pos=mul(float4(o.world.x,i.pos.y*i.appearance.x,o.world.y,1),viewProjection);
    o.uv=i.uv; o.tint=i.appearance.y;
    float2 n=mul(rot,i.normal);
    o.normal=normalize(float3(n.x,1.6,n.y));
    return o;
}
Surface GrassVS(Input i) { return transformGrass(i); }

struct InstanceRecord {
    float4 pose;              // world XZ, cos(yaw), sin(yaw)
    float2 appearance;        // uniform scale, tint
    float2 reserved;
    float4 sphere;            // world center and radius
};
StructuredBuffer<InstanceRecord> records : register(t6);
Buffer<uint> drawIDs : register(t7);
RWBuffer<uint> outputIDs : register(u0);
struct MeshVertex { float3 pos:POSITION; float2 uv:TEXCOORD0; float2 normal:NORMAL; };

bool inGrassRange(float2 offset){
    return grassDistance==0 || dot(offset,offset)<=grassDistance*grassDistance;
}
Surface RangeVS(MeshVertex v,uint lane:SV_InstanceID) {
#ifdef USE_IDS
    uint id=drawIDs[lane];
#else
    uint id=firstInstance+lane;
#endif
    InstanceRecord r=records[id];
    Input i; i.pos=v.pos; i.uv=v.uv; i.normal=v.normal;
    i.pose=r.pose; i.appearance=r.appearance;
    Surface o=transformGrass(i);
#ifndef USE_IDS
    if(!inGrassRange(r.sphere.xz-camera.xz))o.pos=float4(0,0,-1,1);
#endif
    return o;
}

#ifdef RANGE_COMPUTE
// One reservation per nonempty group; group completion order is unrestricted.
RWByteAddressBuffer drawArgs : register(u1);
groupshared uint visibleBits[2];
groupshared uint outputBase;
bool inFrustum(float3 delta,float radius,float z) {
    float sx=length(rightRay.xyz),sy=length(upRay.xyz);
    float x=dot(delta,rightRay.xyz/sx),y=dot(delta,upRay.xyz/sy);
    return z+radius>=.1 && z-radius<=forward.w &&
        abs(x)<=z*sx+radius*sqrt(1+sx*sx) &&
        abs(y)<=z*sy+radius*sqrt(1+sy*sy);
}
groupshared float keys[64];
groupshared uint ids[64];
[numthreads(64,1,1)]
void RangeCS(uint tid:SV_DispatchThreadID,uint lane:SV_GroupIndex) {
    uint id=firstInstance+tid;
    if(lane<2)visibleBits[lane]=0;
    GroupMemoryBarrierWithGroupSync();
    float key=0;
    bool visible=false;
    if(tid<rangeCount) {
        float4 bounds=records[id].sphere;
        float3 delta=bounds.xyz-camera.xyz;
        precise float viewDepth=(delta.x*forward.x+delta.y*forward.y)+delta.z*forward.z;
        key=viewDepth;
        visible=inGrassRange(delta.xz) && inFrustum(delta,bounds.w,key);
    }
#ifdef LOCAL_SORT
    keys[lane]=visible?key:asfloat(0x7f800000);
    ids[lane]=visible?id:0xffffffffu;
#endif
    if(visible)InterlockedOr(visibleBits[lane/32],1u<<(lane%32));
    GroupMemoryBarrierWithGroupSync();
    uint count=countbits(visibleBits[0])+countbits(visibleBits[1]);
    if(count==0)return;
    if(lane==0)drawArgs.InterlockedAdd(4,count,outputBase);
    GroupMemoryBarrierWithGroupSync();
#ifdef LOCAL_SORT
    [unroll] for(uint span=2;span<=64;span*=2) {
        [unroll] for(uint dist=span/2;dist>0;dist/=2) {
            uint peer=lane^dist;
            // A single lane owns both writes of each compare-exchange pair.
            if(lane<peer) {
                float a=keys[lane], b=keys[peer];
                uint ia=ids[lane], ib=ids[peer];
                bool ascending=(lane&span)==0;
                bool swapPair=ascending?(a>b || (a==b && ia>ib)):(a<b || (a==b && ia<ib));
                if(swapPair){keys[lane]=b; keys[peer]=a; ids[lane]=ib; ids[peer]=ia;}
            }
            GroupMemoryBarrierWithGroupSync();
        }
    }
    if(lane<count)outputIDs[outputBase+lane]=ids[lane];
#else
    uint rank=countbits(visibleBits[lane/32]&((1u<<(lane%32))-1));
    if(lane>=32)rank+=countbits(visibleBits[0]);
    if(visible)outputIDs[outputBase+rank]=id;
#endif
}
#endif
void cutout(float2 uv) {
#ifdef COVERAGE_MIP
    clip(maskMap.Sample(linearClamp,uv).r-.5);
#else
    clip(maskMap.SampleLevel(linearClamp,uv,0).r-.5);
#endif
}
void CutDepth(Surface i) { cutout(i.uv); }
struct Buffers { float4 color:SV_Target0; float4 normal:SV_Target1; };
Buffers Material(Surface i) {
    Buffers o;
#ifdef MASKED
    cutout(i.uv);
#endif
#ifdef BIOME
    float2 biomeUV=grassDistance>0?(i.world+float2(0,2.5))/400.64+.5:i.world/float2(46,36)+float2(.5,.11);
    float3 rgb=biomeMap.Sample(linearClamp,biomeUV).rgb*(.52+.6*i.uv.y);
#else
    float3 rgb=colorMap.Sample(linearClamp,i.uv).rgb;
#endif
    o.color=float4(rgb*i.tint,.87);
    o.normal=float4(i.normal*.5+.5,0);
    return o;
}
struct Screen { float4 pos:SV_Position; float2 uv:TEXCOORD0; };
Screen ScreenVS(uint id:SV_VertexID) {
    Screen o; o.uv=float2((id<<1)&2,id&2);
    o.pos=float4(o.uv*float2(2,-2)+float2(-1,1),0,1); return o;
}
float4 Resolve(Screen i):SV_Target {
    int3 p=int3(i.pos.xy,0); float z=gDepth.Load(p).r;
    float3 ray=forward.xyz+rightRay.xyz*(2*i.uv.x-1)+upRay.xyz*(1-2*i.uv.y);
    float3 col;
    if(z<1) {
        float3 albedo=gColor.Load(p).rgb, enc=gNormal.Load(p).rgb;
        float depth=.1*forward.w/(forward.w-z*(forward.w-.1));
        col=albedo*(.45+.61*saturate(dot(normalize(enc*2-1),normalize(float3(-.5,.8,.3)))));
        col=lerp(col,float3(.50,.64,.68),1-exp(-.014*depth));
        if(viewMode==1) col=albedo;
        if(viewMode==2) return float4(enc,1);
        if(viewMode==3) return float4((depth/45).xxx,1);
    } else {
        if(viewMode) return float4(0,0,0,1);
        col=lerp(float3(.56,.7,.76),float3(.20,.39,.61),saturate(ray.y));
        if(ray.y<-.0001) {
            float t=-camera.y/ray.y;
            col=lerp(float3(.095,.106,.043),float3(.54,.68,.73),1-exp(-.035*t));
        }
    }
    return float4(pow(saturate(col),1/2.2),1);
}


struct TreeInput {float3 position:POSITION;float3 normal:NORMAL;float3 color:COLOR;};
struct TreeSurface {float4 position:SV_Position;float3 normal:NORMAL;float3 color:COLOR;};
TreeSurface TreeVS(TreeInput v){
    TreeSurface o;
    o.position=mul(float4(v.position,1),viewProjection);
    o.normal=v.normal;o.color=v.color;
    return o;
}
Buffers TreePS(TreeSurface i){
    Buffers o;
    o.color=float4(i.color,.9);
    o.normal=float4(normalize(i.normal)*.5+.5,0);
    return o;
}
