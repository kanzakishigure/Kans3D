#include "Kans3D/Animation/AnimationProduct.h"
#include "Kans3D/Physics/Cloth/ClothAsset.h"
#include "Kans3D/Physics/PhysicsMaterial.h"
#include "Kans3D/Timeline/Import/TimelineImporter.h"
#include "Kans3D/UI/UIAsset.h"
#include "Panels/UIDesigner/StringTableDocument.h"
#include "Panels/UIDesigner/UIStyleDocument.h"

namespace Kans
{
    namespace
    {
        std::string AutosaveText(std::variant<std::string, AssetError> result)
        {
            if (auto* error = std::get_if<AssetError>(&result))
                throw std::runtime_error(error->Message);
            return std::get<std::string>(std::move(result));
        }

        template<class Value, class Encoder>
        AutosaveSource
        CopySource(const std::filesystem::path& file, const char* kind, const Value& value, Encoder encode)
        {
            return {file, kind, [value, encode] { return AutosaveText(encode(value)); }};
        }

        AutosaveSource CopyText(const std::filesystem::path& file, const char* kind, const AssetDocument& document)
        {
            if (document.Timeline)
                return {file, kind, [data = document.Timeline] { return TimelineImporter::SerializeSource(*data); }};
            return {file, kind, [text = document.Current] { return text; }};
        }
    } // namespace

    AutosaveSource MaterialEditorPanel::CaptureAutosave()
    {
        if (m_Document.Dirty() && !ImGui::IsAnyItemActive())
            return CopyText(GetFile(), "Material", m_Document);
        return CopySource(GetFile(), "Material", m_Source, SerializeMaterialSource);
    }

    AutosaveSource AnimationControllerDocument::CaptureAutosave()
    {
        if (!m_Holder)
            return CopyText(GetFile(), "Animator", m_Document);
        return CopySource(GetFile(), "Animator", m_Data, ControllerSnapshot);
    }

    AutosaveSource AudioEventDocument::CaptureAutosave()
    {
        return CopySource(GetFile(), "Audio event", GetDocument().Get(), SerializeAudioEvent);
    }

    AutosaveSource RagdollEditorPanel::CaptureAutosave()
    {
        return CopySource(GetFile(), "Ragdoll", m_Session.GetData(), [](const auto& data) {
            return YAML::Dump(EncodeRagdollNode(data));
        });
    }

    AutosaveSource VfxModuleDocument::CaptureAutosave()
    {
        if (!EditInProgress())
            return CopyText(GetFile(), "Effect module", Document().ToolDocument());
        return CopySource(GetFile(), "Effect module", Document().Data(), [](const auto& data) {
            return YAML::Dump(Vfx::EncodeModule(data));
        });
    }

    AutosaveSource VfxSystemDocument::CaptureAutosave()
    {
        const bool emitter = Document().GetMode() == VfxSystemEditing::Mode::Emitter;
        if (!EditInProgress())
            return CopyText(GetFile(), emitter ? "Emitter" : "Effect", Document().ToolDocument());
        return CopySource(GetFile(), emitter ? "Emitter" : "Effect", Document().Data(), [emitter](const auto& data) {
            return YAML::Dump(emitter ? Vfx::EncodeEmitter(VfxSystemEditing::UnwrapEmitter(data)) :
                                        Vfx::EncodeSystem(data));
        });
    }
} // namespace Kans
