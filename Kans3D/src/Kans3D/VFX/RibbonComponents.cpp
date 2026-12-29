#include "kspch.h"
#include "RibbonComponents.h"
#include <cmath>

namespace Kans
{
    void TrailComponent::Advance(glm::vec3 position, double time, bool active)
    {
        while (!History.empty() && time - History.front().Time >= Lifetime)
            History.pop_front();
        if (!active || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
        {
            History.clear();
            Recording = false;
            return;
        }
        if (!Emitting || Lifetime <= 0)
        {
            Recording = false;
            return;
        }
        if (!Recording || (!History.empty() &&
                           (time < History.back().Time ||
                            (BreakDistance > 0 && glm::distance(position, History.back().Position) > BreakDistance))))
            History.clear();
        Recording = true;
        // The newest sample follows the emitter between distance thresholds.
        if (History.size() >= 2 &&
            glm::distance(History[History.size() - 2].Position, History.back().Position) < MinimumDistance)
            History.pop_back();
        if (!History.empty() && History.back().Position == position)
            History.back().Time = time;
        else
            History.push_back({position, time});
    }

    namespace
    {
        using glm::vec3;
#define KANS_RIBBON_FUNCTION(...) __VA_ARGS__
#include "RibbonGeometry.inl"
#undef KANS_RIBBON_FUNCTION
    } // namespace

    MeshData Vfx::BuildRibbonMesh(const RibbonStyle&            style,
                                  const std::vector<glm::vec3>& points,
                                  bool                          closed,
                                  glm::vec3                     towardCamera,
                                  bool                          perspective)
    {
        MeshData mesh;
        if (points.size() < 2)
            return mesh;
        auto normal =
            style.Flat || glm::length(towardCamera) < 1e-6f ? glm::vec3(0, 0, 1) : glm::normalize(towardCamera);
        float        total    = 0;
        const size_t segments = points.size() - (closed ? 0 : 1);
        for (size_t i = 0; i < segments; ++i)
            total += glm::distance(points[i], points[(i + 1) % points.size()]);
        if (!(total > 0) || !std::isfinite(total))
            return mesh;
        // Split even two-point paths at interior keys. Preserve the original
        // segment coordinate when using one repeat per piece.
        std::vector<float> cuts;
        for (auto k : style.WidthKeys)
            cuts.push_back(k.x);
        for (auto k : style.Stops)
            cuts.push_back(k.At);
        std::sort(cuts.begin(), cuts.end());
        cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
        auto radius = [&](float t) {
            float pos = 0, width = style.Width;
            for (auto key : style.WidthKeys)
            {
                if (t <= key.x)
                    return .5f * glm::mix(width, key.y, (t - pos) / (key.x - pos));
                pos   = key.x;
                width = key.y;
            }
            return .5f * glm::mix(width, style.EndWidth, (t - pos) / (1 - pos));
        };
        auto gradient = [&](float t) {
            float pos   = 0;
            auto  color = style.Color;
            for (auto key : style.Stops)
            {
                if (t <= key.At)
                    return glm::mix(color, key.Color, (t - pos) / (key.At - pos));
                pos   = key.At;
                color = key.Color;
            }
            return glm::mix(color, style.EndColor, (t - pos) / (1 - pos));
        };
        auto vertex = [&](glm::vec3 p, glm::vec3 direction, float t, float u, float v) {
            auto color = gradient(t);
            mesh.Vertices.push_back({{p.x, p.y, p.z},
                                     {normal.x, normal.y, normal.z},
                                     {u, v},
                                     {color.r, color.g, color.b, color.a},
                                     {direction.x, direction.y, direction.z, 1}});
        };
        float     distance = 0;
        glm::vec3 previousSide(0), firstSide(0);
        uint32_t  previous = 0;
        for (size_t i = 0; i < segments; ++i)
        {
            auto  a = points[i], b = points[(i + 1) % points.size()];
            float length = glm::distance(a, b);
            if (length < 1e-7f)
                continue;
            auto direction = (b - a) / length;
            if (perspective && !style.Flat)
            {
                auto eye = towardCamera - (a + b) * .5f;
                if (glm::length(eye) > 1e-6f)
                    normal = glm::normalize(eye);
            }
            auto  axisHint = std::abs(direction.y) < .9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
            auto  side     = RibbonSide(normal, direction, glm::normalize(glm::cross(axisHint, direction)));
            float t = distance / total, end = (distance + length) / total;
            float u    = style.TextureMode == 0 ? t : style.TextureMode == 1 ? distance : 0;
            float v    = style.TextureMode == 0 ? end : style.TextureMode == 1 ? distance + length : 1;
            auto  base = uint32_t(mesh.Vertices.size());
            auto  pair = [&](glm::vec3 center, float at, float uv) {
                for (float across : {0.f, 1.f})
                    vertex(RibbonEdge(center, side, radius(at), across), direction, at, uv, across);
            };
            pair(a, t, u);
            uint32_t tail   = base;
            auto     extend = [&](float at) {
                const float f = (at - t) / (end - t);
                auto        p = glm::mix(a, b, f);
                pair(p, at, glm::mix(u, v, f));
                for (auto corner : RibbonCorners)
                    mesh.Indices.push_back(tail + corner);
                tail += 2;
            };
            for (auto at : cuts)
                if (at > t && at < end)
                    extend(at);
            extend(end);
            auto join = [&](uint32_t left, uint32_t right, glm::vec3 before, glm::vec3 after, glm::vec3 p, float at) {
                auto sum = before + after;
                if (glm::length(sum) < 1e-5f)
                    return;
                auto        axis   = glm::normalize(sum);
                auto        offset = axis * (radius(at) / glm::clamp(glm::dot(axis, after), .25f, 1.f));
                const float turn   = glm::dot(glm::cross(before, after), normal);
                if (style.RoundCorners && std::abs(turn) > 1e-5f)
                {
                    // The inside edges meet at the miter. Only the outside wedge
                    // remains to fill, so translucent segments share no area.
                    uint32_t inner = turn > 0 ? 1 : 0, outer = 1 - inner;
                    auto     corner = p + (inner ? offset : -offset);
                    mesh.Vertices[left + inner].Position =
                        mesh.Vertices[right + inner].Position = {corner.x, corner.y, corner.z};
                    uint32_t last                             = left + outer;
                    for (uint32_t step = 1; step <= 8; ++step)
                    {
                        auto next = right + outer;
                        if (step < 8)
                        {
                            next        = uint32_t(mesh.Vertices.size());
                            auto radial = glm::normalize(glm::mix(before, after, step / 8.f));
                            vertex(p + radial * (outer ? radius(at) : -radius(at)), direction, at, u, float(outer));
                        }
                        mesh.Indices.insert(mesh.Indices.end(),
                                            {left + inner, inner ? last : next, inner ? next : last});
                        last = next;
                    }
                    return;
                }
                for (uint32_t j : {0u, 1u})
                {
                    auto edge                        = p + (j ? offset : -offset);
                    mesh.Vertices[left + j].Position = mesh.Vertices[right + j].Position = {edge.x, edge.y, edge.z};
                }
            };
            auto disk = [&](glm::vec3 p, float at, float x, int cap) {
                auto center = uint32_t(mesh.Vertices.size());
                vertex(p, direction, at, x, .5f);
                auto           axis  = glm::cross(side, normal);
                const uint32_t steps = 8;
                for (uint32_t j = 0; j <= steps; ++j)
                {
                    float angle = j * 6.283185307f / 16 - cap * 1.570796327f;
                    vertex(p + radius(at) * (axis * std::cos(angle) + side * std::sin(angle)),
                           direction,
                           at,
                           x,
                           .5f + .5f * std::sin(angle));
                    if (j)
                        mesh.Indices.insert(mesh.Indices.end(), {center, center + j, center + j + 1});
                }
            };
            if (base == 0)
                firstSide = side;
            if (base)
                join(previous, base, previousSide, side, a, t);
            if (!base && !closed && style.RoundEnds)
                disk(a, t, u, -1);
            if (end >= 1.f)
            {
                if (!closed && style.RoundEnds)
                    disk(b, end, glm::mix(v, u, .0001f), 1);
                if (closed)
                    join(tail, 0, side, firstSide, b, 1.f);
            }
            previousSide = side;
            previous     = tail;
            distance += length;
        }
        if (!mesh.Indices.empty())
            BuildSingleSection(mesh);
        return mesh;
    }
} // namespace Kans
