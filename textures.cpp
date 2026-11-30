#include "textures.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace {
using Bytes=std::vector<uint8_t>;
using Pixel=std::array<uint8_t,4>;
using Block=std::array<Pixel,16>;

struct BitWriter {
    uint8_t* dst;
    int bit=0;
    void put(unsigned n,int count) {
        for(int i=0;i<count;++i,++bit) dst[bit/8]|=((n>>i)&1)<<(bit%8);
    }
};

void encodeMask(const Block& b,uint8_t* dst) {
    auto ends=std::minmax_element(b.begin(),b.end());
    int hi=(*ends.second)[0],lo=(*ends.first)[0];
    dst[0]=uint8_t(hi);dst[1]=uint8_t(lo);
    if(hi==lo)return;
    BitWriter bits{dst+2};
    for(auto p:b) {
        int step=((hi-p[0])*7+(hi-lo)/2)/(hi-lo);
        bits.put(step==0?0:step==7?1:1+step,3);
    }
}

// BC7 mode 6. The procedural colors are smooth and opaque, so a single
// endpoint pair per block is sufficient. See the Microsoft BC7 mode reference.
void encodeColor(const Block& b,uint8_t* dst) {
    auto brightness=[](Pixel p){return 2*p[0]+4*p[1]+p[2];};
    auto ends=std::minmax_element(b.begin(),b.end(),[&](Pixel a,Pixel c){return brightness(a)<brightness(c);});
    Pixel low=*ends.first,high=*ends.second;
    for(int c=0;c<4;++c){low[c]|=1;high[c]|=1;}
    constexpr int weights[]={0,4,9,13,17,21,26,30,34,38,43,47,51,55,60,64};
    std::array<unsigned,16> indices{};
    for(int i=0;i<16;++i){
        int best=std::numeric_limits<int>::max();
        for(int k=0;k<16;++k){
            int error=0;
            for(int c=0;c<3;++c){
                int decoded=((64-weights[k])*low[c]+weights[k]*high[c]+32)/64;
                int d=decoded-b[i][c];error+=d*d;
            }
            if(error<best){best=error;indices[i]=k;}
        }
    }
    if(indices[0]>=8){std::swap(low,high);for(auto& index:indices)index=15-index;}
    BitWriter bits{dst};
    bits.put(64,7);
    for(int c=0;c<4;++c){bits.put(low[c]>>1,7);bits.put(high[c]>>1,7);}
    bits.put(3,2);
    for(int i=0;i<16;++i)bits.put(indices[i],i==0?3:4);
}

TextureLevel compressLevel(const Bytes& pixels,int n,bool mask) {
    int blocks=(n+3)/4,channels=mask?1:4,blockBytes=mask?8:16;
    TextureLevel level{unsigned(blocks*blockBytes),Bytes(blocks*blocks*blockBytes)};
    for(int y=0;y<blocks;++y)for(int x=0;x<blocks;++x){
        Block b{};
        for(int i=0;i<16;++i){
            int px=std::min(n-1,x*4+i%4),py=std::min(n-1,y*4+i/4);
            std::copy_n(&pixels[(py*n+px)*channels],channels,b[i].begin());
        }
        auto dst=level.data.data()+(y*blocks+x)*blockBytes;
        if(mask)encodeMask(b,dst);else encodeColor(b,dst);
    }
    return level;
}
Bytes downsample(const Bytes& src,int n,int channels) {
    int m=n/2;
    Bytes dst(m*m*channels);
    for(int y=0;y<m;++y)for(int x=0;x<m;++x)for(int c=0;c<channels;++c){
        int i=(2*y*n+2*x)*channels+c;
        int sum=src[i]+src[i+channels]+src[i+n*channels]+src[i+(n+1)*channels];
        dst[(y*m+x)*channels+c]=uint8_t((sum+2)/4);
    }
    return dst;
}
void matchCoverage(Bytes& mask,double fraction) {
    std::array<int,256> hist{};
    for(auto v:mask)++hist[v];
    int target=int(std::lround(fraction*mask.size())),bestError=std::abs(target),covered=0,threshold=256;
    for(int v=255;v>0;--v) {
        covered+=hist[v];int err=std::abs(covered-target);
        if(err<bestError || (err==bestError && std::abs(v-128)<std::abs(threshold-128))){
            bestError=err;threshold=v;
        }
    }
    for(auto& v:mask)v=uint8_t(std::min(255,128*int(v)/threshold));
}
}
std::vector<TextureLevel> makeLevels(const Bytes& source,int size,bool mask,bool compress) {
    int channels=mask?1:4;
    double fraction=mask?double(std::count_if(source.begin(),source.end(),[](auto v){return v>=128;}))/source.size():0;
    Bytes averaged=source;
    std::vector<TextureLevel> levels;
    for(int n=size;;n/=2){
        Bytes pixels=averaged;
        if(mask && n<size)matchCoverage(pixels,fraction);
        if(compress)levels.push_back(compressLevel(pixels,n,mask));
        else levels.push_back({unsigned(n*channels),std::move(pixels)});
        if(n==1)break;
        averaged=downsample(averaged,n,channels);
    }
    return levels;
}
