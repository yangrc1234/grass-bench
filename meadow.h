#pragma once
#include <vector>
#include <cstdint>
struct Vertex { float x,y,z,u,v,nx,nz; };
struct Mesh { std::vector<Vertex> vertices; std::vector<uint16_t> indices; };
struct Instance { float x,z,c,s,scale,tint; };
struct Meadow {
    Mesh meshes[3];
    std::vector<Instance> instances;
    static constexpr int atlasSize=512, biomeSize=128;
    std::vector<uint8_t> mask, albedo, biome;
    explicit Meadow(bool wide=false);
};
