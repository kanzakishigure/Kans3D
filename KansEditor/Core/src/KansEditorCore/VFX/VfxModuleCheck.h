#pragma once
#include "Kans3D/Core/Base/Api.h"
#include "Kans3D/VFX/VfxCompiler.h"

namespace Kans::VfxModuleEditing
{
    const std::map<AssetID, std::filesystem::path>& BuiltinLibrary();
    inline Vfx::Module                              CopyModule(const Vfx::Module& source)
    {
        auto copy     = source;
        copy.Identity = AssetID(SourceAssetID::Generate(), 1);
        if (copy.Category == "Built-in")
            copy.Category.clear();
        return copy;
    }
    KANS_EDITOR_API Vfx::Value DefaultPinValue(Vfx::Type);
    bool             IsGridOp(const std::string&);
    KANS_EDITOR_API std::string InterfaceKind(const std::string&);
    KANS_EDITOR_API const Vfx::Node* FindNode(const Vfx::Module&, const std::string&);
    struct Diagnostic
    {
        std::string Node, Pin, Message;
        bool        Warning = false;
    };
    // ---- Module test compile ----
    // Compiles the module alone: a minimal system whose one emitter uses it in its first allowed
    // stage, with data interfaces bound for its named inputs. Errors of other assets are kept with
    // an empty node. `resolve` finds other scripts (functions, dynamic inputs).
    KANS_EDITOR_API std::vector<Diagnostic> TestCompile(const Vfx::Module&, const Vfx::ModuleResolver& resolve = {});

} // namespace Kans::VfxModuleEditing
