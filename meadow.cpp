#include "meadow.h"
#include <cmath>
#include <algorithm>
#include <random>

namespace {
constexpr int blades=6;
constexpr float levels[]={0,.46f,.79f,1};
constexpr float widths[]={.039f,.033f,.019f,0};
float height(int b) { return .59f+.32f*std::abs(std::sin(b*2.74f+.3f)); }
float center(int b,float t) {
    return (b+.5f)/blades + (b-2.5f)*.025f*t*t + .014f*std::sin(4.f*b)*t;
}
float halfWidth(int b,int row) { return widths[row]*(.87f+.13f*std::cos(b*1.4f)); }
float section(float y,int b,float& mid,float& width) {
    float t=y/height(b);
    int r=t<levels[1]?0:t<levels[2]?1:2;
    float f=std::clamp((t-levels[r])/(levels[r+1]-levels[r]),0.f,1.f);
    mid=std::lerp(center(b,levels[r]),center(b,levels[r+1]),f);
    width=std::lerp(halfWidth(b,r),halfWidth(b,r+1),f);
    return t;
}
uint8_t byte(float x) { return uint8_t(std::clamp(x,0.f,1.f)*255+.5f); }
}
Meadow::Meadow(bool wide) {
    // All representations use exactly the same three oriented tufts and atlas space.
    for(int plane=0;plane<3;++plane) {
        float a=plane*2.0943951f, c=std::cos(a), s=std::sin(a);
        auto add=[&](Mesh& m,float u,float v) {
            float x=(u-.5f)*.42f, z=.024f;
            m.vertices.push_back({x*c-z*s,v*.41f,x*s+z*c,u,v,-s,c});
        };
        auto quad=[](Mesh& m,uint16_t k) {
            m.indices.insert(m.indices.end(),{k,uint16_t(k+1),uint16_t(k+2),uint16_t(k+1),uint16_t(k+3),uint16_t(k+2)});
        };
        auto& card=meshes[0];
        uint16_t start=uint16_t(card.vertices.size());
        add(card,0,0); add(card,1,0); add(card,0,1); add(card,1,1); quad(card,start);
        for(int b=0;b<blades;++b) {
            // One slanted quad encloses the entire bent silhouette. Bounds are
            // conservative because both edges are piecewise linear between knots.
            float base=center(b,0),tip=center(b,1),left=0,right=0;
            for(int row=0;row<4;++row) {
                float offset=center(b,levels[row])-std::lerp(base,tip,levels[row]);
                left=std::min(left,offset-halfWidth(b,row));
                right=std::max(right,offset+halfWidth(b,row));
            }
            auto& trimmed=meshes[1];
            uint16_t j=uint16_t(trimmed.vertices.size());
            constexpr float border=.002f;
            add(trimmed,base+left-border,0); add(trimmed,base+right+border,0);
            add(trimmed,tip+left-border,height(b)+border); add(trimmed,tip+right+border,height(b)+border);
            quad(trimmed,j);
            auto& m=meshes[2];
            for(int row=0;row<4;++row) {
                float t=levels[row],u=center(b,t),y=height(b)*t,w=halfWidth(b,row);
                uint16_t k=uint16_t(m.vertices.size());
                add(m,u-w,y);
                if(row==3) {
                    m.indices.insert(m.indices.end(),{uint16_t(k-2),uint16_t(k-1),k});
                } else {
                    add(m,u+w,y);
                    if(row) quad(m,uint16_t(k-2));
                }
            }
        }
    }
    mask.resize(atlasSize*atlasSize); albedo.resize(mask.size()*4);
    for(int y=0;y<atlasSize;++y) for(int x=0;x<atlasSize;++x) {
        float u=(x+.5f)/atlasSize,v=(y+.5f)/atlasSize, nearest=1e5f,t=0,edge=0;
        int blade=0,i=x+y*atlasSize;
        for(int b=0;b<blades;++b) {
            float mid,w, h=section(v,b,mid,w), d=std::abs(u-mid);
            if(h<=1 && d<w) mask[i]=255;
            float dist=d+std::max(0.f,h-1)*.5f;
            if(dist<nearest) { nearest=dist; t=std::min(1.f,h); edge=(u-mid)/std::max(.006f,w); blade=b; }
        }
        float rib=.06f*std::exp(-8*std::abs(edge))+.018f*std::sin(edge*19+blade);
        albedo[4*i]=byte(.075f+.23f*t+rib); albedo[4*i+1]=byte(.17f+.32f*t+rib);
        albedo[4*i+2]=byte(.031f+.09f*t); albedo[4*i+3]=255;
    }
    biome.resize(biomeSize*biomeSize*4);
    for(int y=0;y<biomeSize;++y) for(int x=0;x<biomeSize;++x) {
        float h=.5f+.21f*std::sin(x*.13f)+.16f*std::cos(y*.21f+x*.04f)+.13f*std::sin((x+y)*.31f);
        int i=4*(x+y*biomeSize);
        biome[i]=byte(.13f+.19f*h); biome[i+1]=byte(.37f+.09f*h); biome[i+2]=byte(.06f+.05f*h); biome[i+3]=255;
    }
    std::mt19937 rng(1307);
    auto rand01=[&]() { return float(rng()>>8)*(1.f/16777216); };
    // The wide field is centered on the benchmark camera (0, -2.5).
    int columns=wide?1252:144, rows=wide?1252:112;
    instances.reserve(columns*rows);
    for(int z=0;z<rows;++z) for(int x=0;x<columns;++x) {
        float px=(x+rand01()-columns/2)*.32f;
        float pz=(z+rand01()-(wide?rows/2:12))*.32f+(wide?-2.5f:0.f);
        float a=rand01()*6.2831853f;
        instances.push_back({px,pz,std::cos(a),std::sin(a),.8f+.42f*rand01(),.85f+.23f*rand01()});
    }
}

