#pragma once
#include "Kans3D/Scene/Entity.h"
#include "Kans3D/Tiles/TileBrush.h"
namespace Kans
{
    struct TilePalette
    {
        TileBrush  Brush;
        UUID       Owner    = 0;
        bool       Painting = false, Dragging = false;
        glm::ivec2 Start {}, Last {};
        TileCells  Before;
        bool       Active(Entity e)
        {
            if (!Painting)
                return false;
            if (!e || e.GetUUID() != Owner || !e.HasComponent<TilemapComponent>() ||
                !e.GetComponent<TilemapComponent>().Set.IsValid())
            {
                Painting = Dragging = false;
                Before              = {};
            }
            return Painting;
        }
    };
    inline TilePalette& CurrentPalette()
    {
        static thread_local TilePalette palette;
        return palette;
    }
} // namespace Kans
