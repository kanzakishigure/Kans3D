#pragma once
#include "Kans3D/UI/UIInstance.h"

namespace Kans
{
    inline std::shared_ptr<UIInstance> StyleExample(UIWidgetType type, const YAML::Node& source)
    {
        UIData   data;
        UIWidget w;
        w.Name                = "Example";
        w.ID                  = 1;
        w.Type                = type;
        w.Rect.Pivot          = {0, 0};
        w.Rect.Position       = {6, 8};
        w.Rect.Size           = {148, 52};
        auto id               = AssetID(SourceAssetID::Generate(), 1);
        w.Properties["Style"] = id.ToString();
        if (type == UIWidgetType::Text || type == UIWidgetType::InputField)
            w.Properties["Text"] = "Example";
        else if (UIInteractive(type) && type != UIWidgetType::ScrollView)
        {
            UIWidget label;
            label.Name               = "Caption";
            label.Type               = UIWidgetType::Text;
            label.ID                 = 2;
            label.Rect.Pivot         = {0, 0};
            label.Rect.Position      = {12, 10};
            label.Rect.Size          = {124, 36};
            label.Properties["Text"] = "Example";
            w.Children.push_back(label);
        }
        data.Widgets.push_back(w);
        auto screen = std::make_shared<UIInstance>(CreateRef<UIAsset>(data));
        screen->SetStyles(
            [id, style = CreateRef<UIStyle>(source)](AssetID key) { return key == id ? style : nullptr; });
        return screen;
    }
} // namespace Kans
