#pragma once
#include "Kans3D/Core/Base/Api.h"

#include "Kans3D/Core/FileSystem/FileSystem.h"
#include "Kans3D/Renderer/Resource/Texture.h"

namespace Kans
{
    class EditorResources
    {
    public:
        static KANS_EDITOR_API Ref<Texture2D> FbxFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> FolderIcon;
        static KANS_EDITOR_API Ref<Texture2D> FolderOpenIcon;
        static KANS_EDITOR_API Ref<Texture2D> ObjFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> GltfFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> GlbFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> BlendFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> DaeFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> MeshFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> ShaderFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> TextureFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> ModelFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> SceneFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> MaterialFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> ScriptFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> AudioFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> FontFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> UIFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> TimelineFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> ActionFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> ExpressionFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> VfxFileIcon;
        static KANS_EDITOR_API Ref<Texture2D> FileIcon;

        static KANS_EDITOR_API Ref<Texture2D> BorderShadow;

        static KANS_EDITOR_API void Init();
        static KANS_EDITOR_API void ShutDown();
        static KANS_EDITOR_API Ref<Texture2D> GetFileIcon(const std::filesystem::path& path);

    private:
        static KANS_EDITOR_API Ref<Texture2D> LoadTexture(const std::string& relativePath);
    };
} // namespace Kans
