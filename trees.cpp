#include "trees.h"
#include <cmath>
#include <random>

namespace {
using Vec=DirectX::XMFLOAT3;
Vec operator+(Vec a,Vec b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
Vec operator-(Vec a,Vec b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
Vec operator*(Vec a,float k){return {a.x*k,a.y*k,a.z*k};}
Vec cross(Vec a,Vec b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
Vec unit(Vec a){return a*(1.f/sqrtf(a.x*a.x+a.y*a.y+a.z*a.z));}
Vec radial(float a){return {cosf(a),0,sinf(a)};}
constexpr Vec up{0,1,0};
struct Builder {
    std::mt19937 rng{413};
    std::vector<TreeVertex> vertices;
    float rand(float lo,float hi){return lo+(hi-lo)*float(rng()>>8)/16777216.f;}
    void branch(Vec p,Vec q,float r,float tip){
        Vec axis=unit(q-p),u=unit(cross(axis,{0,0,1})),v=cross(axis,u);
        for(int i=0;i<7;++i){
            Vec a=u*cosf(.897598f*i)+v*sinf(.897598f*i);
            Vec b=u*cosf(.897598f*(i+1))+v*sinf(.897598f*(i+1));
            Vec bark{.19f,.125f,.074f};
            TreeVertex A{p+a*r,a,bark},B{p+b*r,b,bark},C{q+a*tip,a,bark},D{q+b*tip,b,bark};
            vertices.insert(vertices.end(),{A,B,C,B,D,C});
        }
    }
    void leaves(Vec base,float scale,float warmth){
        for(int k=0;k<40;++k){
            float a=rand(0,6.283f),radius=sqrtf(rand(0,1));
            Vec dir=radial(a);
            Vec p=base+(dir*radius+up*rand(-.48f,.50f))*scale;
            Vec side=radial(a+1.5708f)*rand(.13f,.23f)*scale;
            Vec end=p+(dir+up*rand(-.7f,.55f))*rand(.40f,.71f)*scale;
            Vec mid=(p+end)*.5f+up*.07f*scale;
            Vec n=unit(cross(side,end-p));if(n.y<0)n=n*(-1);
            Vec c=Vec{.094f+warmth,.22f+warmth*.5f,.043f}*rand(.68f,1.34f);
            TreeVertex A{p,n,c},B{mid+side,n,c},C{mid-side,n,c},D{end,n,c};
            vertices.insert(vertices.end(),{A,B,C,B,D,C});
        }
    }
    void tree(Vec root,float h,float warmth){
        Vec p=root;
        float yaw=rand(0,6.283f);
        for(int j=0;j<7;++j){
            Vec q=p+(up+radial(yaw+j*.6f)*.14f)*(h/7);
            branch(p,q,h*(.029f-.0037f*j),h*(.0253f-.0037f*j));
            if(j>=1){
                for(int k=0;k<3;++k){
                    float a=yaw+j*2.40f+k*2.094f+rand(-.27f,.27f);
                    float length=h*(.37f-.035f*j)*rand(.82f,1.15f);
                    Vec fork=p+(radial(a)+up*rand(.4f,.8f))*length;
                    branch(p,fork,h*.012f,h*.0045f);
                    for(int t=-1;t<=1;++t){
                        Vec end=fork+(radial(a+t*.91f)+up*rand(.3f,1.1f))*length*.59f;
                        branch(fork,end,h*.005f,h*.0009f);
                        leaves(end,h*.094f,warmth);
                        leaves((end+fork)*.5f,h*.073f,warmth);
                    }
                }
            }
            p=q;
        }
    }
};
}
std::vector<TreeVertex> makeMeadowTrees(){
    Builder b;
    b.tree({-6,0,9},5.8f,.025f);
    b.tree({8,0,13},6.9f,0);
    b.tree({-13,0,18},7.4f,.015f);
    b.tree({-2,0,23},5.3f,.04f);
    b.tree({4,0,28},6.1f,.01f);
    b.tree({15,0,26},6.6f,.05f);
    return std::move(b.vertices);
}
