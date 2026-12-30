#pragma once
#include "Kans3D/Asset/Runtime/MeshData.h"
#include <glm/glm.hpp>
#include <algorithm>
#include <cstring>

namespace Kans
{
    // Orthographic depth in [0,1]. CPU rasterization allows spawn-time queries
    // without a graphics device or a synchronous texture readback.
    struct OcclusionMap
    {
        struct Input
        {
            Ref<const MeshAsset> Mesh;
            uint32_t Section;
            glm::mat4 Transform;
            bool operator==(const Input& b) const
            {
                return Mesh == b.Mesh && Section == b.Section && Transform == b.Transform;
            }
        };
        std::vector<Input> Inputs;
        int Size = 0;
        glm::mat4 Projection {1};
        std::vector<float> Packed;
        uint64_t Revision = 0;

        void Triangle(glm::vec3 a, glm::vec3 b, glm::vec3 c)
        {
            auto lo = glm::min(a,glm::min(b,c));
            auto hi = glm::max(a,glm::max(b,c));
            if (glm::any(glm::lessThan(hi,glm::vec3(0))) || glm::any(glm::greaterThan(lo,glm::vec3(1))))
                return;
            glm::vec2 u(b-a), v(c-a);
            float det = u.x*v.y-u.y*v.x;
            if (std::abs(det)<1e-12f) return;
            auto begin = glm::ivec2(glm::max(glm::vec2(lo),glm::vec2(0))*float(Size));
            auto end = glm::min(glm::ivec2(Size-1),glm::ivec2(glm::min(glm::vec2(hi),glm::vec2(1))*float(Size)));
            for (int y=begin.y;y<=end.y;++y)
                for (int x=begin.x;x<=end.x;++x)
                {
                    glm::vec2 d=(glm::vec2(x,y)+.5f)/float(Size)-glm::vec2(a);
                    float s=(d.x*v.y-d.y*v.x)/det, t=(u.x*d.y-u.y*d.x)/det;
                    if (s<0 || t<0 || s+t>1) continue;
                    float z=a.z+s*(b.z-a.z)+t*(c.z-a.z);
                    auto& depth=Packed[16+y*Size+x];
                    if (z>=0 && z<depth) depth=z;
                }
        }
        void Update(int size, glm::mat4 projection, std::vector<Input> inputs)
        {
            if (Size==size && Projection==projection && Inputs==inputs) return;
            Size=size;
            Projection=projection;
            Inputs=std::move(inputs);
            ++Revision;
            Packed.assign(16+Size*Size,1.f);
            std::memcpy(Packed.data(), &Projection, sizeof(Projection));
            for (const auto& input:Inputs)
            {
                const auto& data=input.Mesh->GetGeometry();
                const auto& part=data.Sections.at(input.Section);
                auto matrix=Projection*input.Transform;
                auto vertex=[&](size_t index) {
                    const auto& p=data.Vertices[data.Indices[index]].Position;
                    return glm::vec3(matrix*glm::vec4(p[0],p[1],p[2],1));
                };
                for (size_t i=part.FirstIndex;i+2<part.FirstIndex+part.IndexCount;i+=3)
                    Triangle(vertex(i),vertex(i+1),vertex(i+2));
            }
        }
        bool Covered(glm::vec3 position) const
        {
            glm::vec3 p(Projection*glm::vec4(position,1));
            if (!Size || glm::any(glm::lessThan(p,glm::vec3(0))) || glm::any(glm::greaterThanEqual(p,glm::vec3(1))))
                return false;
            return p.z>Packed[16+int(p.y*Size)*Size+int(p.x*Size)]+.001f;
        }
    };
}

