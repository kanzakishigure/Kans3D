#pragma once
#include <algorithm>
#include <glm/glm.hpp>

namespace Kans
{
    // In local units, from the bottom left. The source border is left, bottom, right, top.
    struct SpriteLayout
    {
        glm::vec2 Size {}, Native {};
        glm::vec4 Border {};
        bool      Repeat = false;
    };

    template<class Emit>
    void SliceSprite(const SpriteLayout& layout, glm::vec4 uv, bool flipX, bool flipY, Emit emit)
    {
        struct Axis
        {
            float Position[4], UV[4], Repeat;
        };
        auto axis = [&](float size, float native, float first, float last, float u0, float u1, bool flip) {
            first       = (std::max)(0.f, first);
            last        = (std::max)(0.f, last);
            float total = first + last;
            if (total >= native && total > 0)
            {
                first = native * (first / total);
                last  = native - first;
            }
            float a = first, b = size - last;
            if (size <= first + last && first + last > 0)
                a = b = size * (first / (first + last));
            float middle = native - first - last;
            float repeat = layout.Repeat && middle > 0 ? (b - a) / middle : 1;
            Axis  result {{0, a / size, b / size, 1},
                          {u0, u0 + (u1 - u0) * (first / native), u1 - (u1 - u0) * (last / native), u1},
                         repeat};
            for (float& p : result.Position)
                p = (flip ? 1.f - p : p) - .5f;
            return result;
        };
        if (!(layout.Size.x > 0 && layout.Size.y > 0 && layout.Native.x > 0 && layout.Native.y > 0))
            return;
        auto v = layout.Border;
        auto x = axis(layout.Size.x, layout.Native.x, v.x, v.z, uv.x, uv.z, flipX);
        auto y = axis(layout.Size.y, layout.Native.y, v.y, v.w, uv.y, uv.w, flipY);
        for (int j = 0; j < 3; ++j)
            for (int i = 0; i < 3; ++i)
                if (x.Position[i] != x.Position[i + 1] && y.Position[j] != y.Position[j + 1])
                    emit(glm::vec4(x.Position[i], y.Position[j], x.Position[i + 1], y.Position[j + 1]),
                         glm::vec4(x.UV[i], y.UV[j], x.UV[i + 1], y.UV[j + 1]),
                         glm::vec2(i == 1 ? x.Repeat : 1, j == 1 ? y.Repeat : 1));
    }
} // namespace Kans
