#include "pm_model.h"

#include <cstdio>
#include <cstring>

namespace pm {

namespace {

float read_f32(const unsigned char*& p)
{
    float v = 0.0f;
    std::memcpy(&v, p, sizeof v);
    p += sizeof v;
    return v;
}

unsigned int read_u32(const unsigned char*& p)
{
    unsigned int v = 0;
    std::memcpy(&v, p, sizeof v);
    p += sizeof v;
    return v;
}

}  // namespace

bool load_pmm(const std::string& path, std::vector<ModelPart>* out)
{
    if (out) out->clear();
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;

    char magic[4] = {0, 0, 0, 0};
    if (std::fread(magic, 1, 4, f) != 4 || std::memcmp(magic, "PMM1", 4) != 0) {
        std::fclose(f);
        return false;
    }
    unsigned int parts = 0;
    if (std::fread(&parts, sizeof parts, 1, f) != 1) {
        std::fclose(f);
        return false;
    }
    if (parts > 4096) {
        std::fclose(f);
        return false;
    }

    std::vector<ModelPart> models(parts);
    for (unsigned int i = 0; i < parts; ++i) {
        unsigned int nv = 0, ni = 0;
        if (std::fread(&nv, sizeof nv, 1, f) != 1 || std::fread(&ni, sizeof ni, 1, f) != 1) {
            std::fclose(f);
            return false;
        }
        if (nv > 4000000u || ni > 12000000u) {
            std::fclose(f);
            return false;
        }
        float base[3] = {0.6f, 0.6f, 0.6f};
        unsigned int role = 3;
        if (std::fread(base, sizeof base, 1, f) != 1) {
            std::fclose(f);
            return false;
        }
        if (std::fread(&role, sizeof role, 1, f) != 1) {
            std::fclose(f);
            return false;
        }
        float alpha = 1.0f;
        if (std::fread(&alpha, sizeof alpha, 1, f) != 1) {
            std::fclose(f);
            return false;
        }
        const unsigned char* raw = nullptr;
        std::vector<unsigned char> vbuf((size_t)nv * 32);
        std::vector<unsigned char> ibuf((size_t)ni * 4);
        if (nv && std::fread(vbuf.data(), 1, vbuf.size(), f) != vbuf.size()) {
            std::fclose(f);
            return false;
        }
        if (ni && std::fread(ibuf.data(), 1, ibuf.size(), f) != ibuf.size()) {
            std::fclose(f);
            return false;
        }

        ModelPart& part = models[i];
        part.base = {base[0], base[1], base[2]};
        part.role = (int)(role % 8u);
        part.opacity = alpha;
        part.mesh.positions.resize(nv);
        part.mesh.normals.resize(nv);
        part.mesh.uvs.resize(nv);
        raw = vbuf.data();
        for (unsigned int v = 0; v < nv; ++v) {
            const float x = read_f32(raw), y = read_f32(raw), z = read_f32(raw);
            const float nx = read_f32(raw), ny = read_f32(raw), nz = read_f32(raw);
            const float u = read_f32(raw), w = read_f32(raw);
            part.mesh.positions[v] = {x, y, z};
            part.mesh.normals[v] = {nx, ny, nz};
            part.mesh.uvs[v] = {u, w};
        }
        part.mesh.indices.resize(ni);
        raw = ibuf.data();
        for (unsigned int k = 0; k < ni; ++k) part.mesh.indices[k] = read_u32(raw);
    }
    std::fclose(f);
    if (out) *out = std::move(models);
    return true;
}

}  // namespace pm
