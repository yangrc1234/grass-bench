#pragma once
#include <DirectXMath.h>
#include <vector>

struct TreeVertex { DirectX::XMFLOAT3 position, normal, color; };
std::vector<TreeVertex> makeMeadowTrees();
