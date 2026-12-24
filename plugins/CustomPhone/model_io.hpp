#pragma once
#include "model.hpp"
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace phone {
// PHONEM1: little endian header, interleaved float32 position/normal/uv + BGRA8,
// then uint32 triangle indices. No executable data or external references.
inline Mesh ReadMesh(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open model");
    auto read = [&](void* p,std::size_t n) { if (!in.read(static_cast<char*>(p),static_cast<std::streamsize>(n))) throw std::runtime_error("Truncated model"); };
    std::array<char,8> magic{}; read(magic.data(),magic.size());
    if (std::memcmp(magic.data(),"PHONEM1\0",8)) throw std::runtime_error("Unsupported model format");
    std::uint32_t vertices{},indices{};read(&vertices,4);read(&indices,4);
    if (!vertices || vertices>300000 || !indices || indices>1800000 || indices%3) throw std::runtime_error("Model exceeds mesh limits");
    const auto expected=16ull+36ull*vertices+4ull*indices;
    if (std::filesystem::file_size(path)!=expected) throw std::runtime_error("Invalid model byte count");
    Mesh mesh;mesh.positions.resize(vertices);mesh.normals.resize(vertices);mesh.uv.resize(vertices);mesh.colors.resize(vertices);mesh.indices.resize(indices);
    for (std::uint32_t i=0;i<vertices;++i) {
        float v[8]{}; read(v,sizeof(v));
        for (float x:v) if (!std::isfinite(x)) throw std::runtime_error("Nonfinite mesh data");
        if (std::abs(v[0])>1000 || std::abs(v[1])>1000 || std::abs(v[2])>1000) throw std::runtime_error("Model coordinate exceeds 10 metres");
        mesh.positions[i]={v[0],v[1],v[2]};mesh.normals[i]={v[3],v[4],v[5]};mesh.uv[i]={v[6],v[7]};
        read(&mesh.colors[i],4);
    }
    read(mesh.indices.data(),4ull*indices);
    for (auto i:mesh.indices) if (i<0 || static_cast<std::uint32_t>(i)>=vertices) throw std::runtime_error("Triangle index outside vertex range");
    return mesh;
}
}
