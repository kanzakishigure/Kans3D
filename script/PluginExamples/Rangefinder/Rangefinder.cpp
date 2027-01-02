#include <imgui.h>
#include <cmath>
#include <Kans3D/Plugin/PluginModule.h>
#include <Kans3D/Renderer/Features/RenderFeatureOutput.h>

namespace
{
    using namespace Kans;

    // Zero hides the sight. Spacing is measured in thousandths of the short screen axis.
    struct Sight
    {
        int Spacing = 24;
    };

    void DrawSight(RenderFrame& frame, RenderGraphContext& pass, glm::vec2 extent, int spacing)
    {
        auto  output = GetRenderFeatureOutput(frame);
        auto& batch  = output.Sprites;
        batch.SetTarget(output.Device, output.Target);
        batch.SetCommandList(&pass.Commands);
        batch.BeginScene(OrthographicCamera(-extent.x, extent.x, -extent.y, extent.y),
                         {false, false, RenderHardware::CompareOp::Always});

        // The dark keyline keeps the luminous markings readable against bright skies.
        const glm::vec4 ink(.004f, .013f, .02f, .88f), mint(.22f, 1, .77f, 1), amber(1, .4f, .06f, 1);
        auto            mark = [&](glm::vec2 centre, glm::vec2 size, float angle, glm::vec4 color) {
            batch.DrawRotateQuad(centre, angle, size + 3.f, ink);
            batch.DrawRotateQuad(centre, angle, size, color);
        };
        for (int i = 0; i < 120; ++i)
        {
            const float     angle = i * 6.2831853f / 120;
            const glm::vec2 axis(std::cos(angle), std::sin(angle));
            const bool      major = i % 10 == 0;
            mark(axis * 345.f, major ? glm::vec2(28, 5) : glm::vec2(9, 2), angle, major ? amber : mint);
            if (i % 30 == 0)
                mark(axis * 270.f, {105, 3}, angle, mint);
        }
        for (int i = 1; i <= 5; ++i)
        {
            const float offset = float(i * spacing);
            for (float side : {-1.f, 1.f})
                mark({side * offset, 0}, {2, i % 2 ? 10.f : 18.f}, 0, mint);
            mark({0, -offset}, {float(48 - 6 * i), 2}, 0, mint);
        }
        mark({0, 0}, {8, 8}, .785398f, amber);
        batch.EndScene();
        batch.SetCommandList(nullptr);
        batch.ClearTarget();
    }

    class Rangefinder final : public RenderFeature
    {
        int Spacing = 0;

    public:
        void Prepare(RenderView&, RenderFrame& frame) override
        {
            auto camera = GetRenderFeatureCamera(frame);
            Spacing     = camera && camera.HasComponent<Sight>() ? camera.GetComponent<Sight>().Spacing : 0;
        }
        bool RunsAt(RenderExtensionPoint point) const override
        {
            return Spacing > 0 && point == RenderExtensionPoint::Overlay;
        }
        void AddPasses(RenderExtensionPoint, const RenderFeatureContext& context) override
        {
            const glm::vec2 size(context.View.Viewport);
            const auto      extent = size * (500.f / std::fmin(size.x, size.y));
            context.Graph.AddPass("Rangefinder",
                                  context.Target,
                                  [frame = context.Frame, extent, spacing = Spacing](RenderGraphContext& pass) {
                                      DrawSight(*frame, pass, extent, spacing);
                                  });
        }
    };
} // namespace

KANS_PLUGIN_MODULE(Rangefinder)
{
    ComponentRegistry components;
    auto              sight = components.Register<Sight>("Rangefinder", "+", "Camera");
    sight.Serialize         = [](Entity entity) { return std::to_string(entity.GetComponent<Sight>().Spacing); };
    sight.Deserialize       = [](Entity entity, const std::string& text) {
        if (!entity.HasComponent<Sight>())
            entity.AddComponent<Sight>();
        const int spacing = std::clamp(std::stoi(text), 0, 40);
        entity.PatchComponent<Sight>([&](Sight& value) { value.Spacing = spacing; });
    };
    sight.Draw = [](Entity entity, ComponentUI&) {
        int spacing = entity.GetComponent<Sight>().Spacing;
        if (ImGui::SliderInt("Spacing", &spacing, 0, 40, spacing ? "%d" : "Off", ImGuiSliderFlags_AlwaysClamp))
            entity.PatchComponent<Sight>([&](Sight& value) { value.Spacing = spacing; });
    };
    context.RegisterComponent(std::move(sight));
    context.RegisterRenderFeature("Rangefinder", [] { return std::make_unique<Rangefinder>(); },
                                  {FeatureShader::SpriteBatch});
}
