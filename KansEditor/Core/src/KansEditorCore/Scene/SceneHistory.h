#pragma once
#include "Kans3D/Core/Base/Api.h"
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "Kans3D/Scene/Scene.h"
#include "Kans3D/Scene/Serialization/SceneSnapshot.h"

namespace Kans
{
    class SceneHistory
    {
    public:
        static constexpr size_t Limit = 100;

        // Starts over from the scene's current state, which counts as saved.
        KANS_EDITOR_API void Reset(const Scene& scene);
        // Adds a step when the scene differs from the last recorded state.
        KANS_EDITOR_API bool Record(const Scene& scene);
        // These changes validate the affected field themselves before swapping it.
        struct FieldChange
        {
            std::function<void(Scene&)> Swap;
            void                        operator()(Scene& scene) { Swap(scene); }
        };
        using Journal = std::vector<std::function<void(Scene&)>>;
        void                     RecordTool(Scene&                   scene,
                                            std::string              label,
                                            std::vector<std::string> fields,
                                            Journal                  changes,
                                            std::vector<UUID>        ids,
                                            SceneSnapshot&           before,
                                            bool                     structural,
                                            std::function<void(Scene&, bool)> restoreFiles = {});
        const std::string&       Refusal() const { return m_Refusal; }
        std::vector<std::string> Fields(bool redo) const;
        KANS_EDITOR_API bool     Undo(Scene& scene);
        KANS_EDITOR_API bool     Redo(Scene& scene);

        int StepsThrough(uint64_t stamp) const
        {
            int count = 0;
            for (auto it = m_Undo.rbegin(); it != m_Undo.rend(); ++it)
            {
                ++count;
                if (it->Stamp == stamp)
                    return count;
            }
            return 0;
        }
        // Retain the edit state even when the live scene enters Play or receives another edit.
        KANS_EDITOR_API std::function<void(Scene&)> EditedScene() const;
        bool CanUndo() const { return !m_Undo.empty(); }
        bool CanRedo() const { return !m_Redo.empty(); }
        // Names of the steps, most recent first.
        KANS_EDITOR_API std::vector<std::string> UndoLabels() const;
        KANS_EDITOR_API std::vector<std::string> RedoLabels() const;

        // When the step Undo (Redo) would apply was recorded (NextEditStamp); nothing without one.
        KANS_EDITOR_API std::optional<uint64_t> UndoStamp() const;
        KANS_EDITOR_API std::optional<uint64_t> RedoStamp() const;

        void     MarkSaved() { m_SavedVersion = m_Version; }
        void     MarkRecovered() { m_SavedVersion = 0; }
        bool     IsModified() const { return m_Version != m_SavedVersion; }
        uint64_t Version() const { return m_Version; }

    private:
        struct Step
        {
            Journal                                       Changes;
            std::function<void(Scene&, bool)>             RestoreFiles;
            std::map<UUID, std::optional<EntitySnapshot>> Expected;
            bool                                          Structural = false;
            std::vector<std::string>                      Fields;
            bool                                          Settings = false;
            SceneSnapshot                                 Before, After;
            uint64_t                                      BeforeVersion = 0, AfterVersion = 0;
            uint64_t                                      Stamp = 0;
            std::string                                   Label;
        };
        bool                                          ApplyStep(Scene& scene, Step& step, bool redo);
        void                                          Refresh(Scene& scene, Step& step);
        std::string                                   m_Refusal;
        bool                                          m_TrackSnapshot = false;
        std::deque<Step>                              m_Undo; // Oldest first.
        std::vector<Step>                             m_Redo; // Next redo last.
        struct Baseline
        {
            SceneSnapshot Current;
            std::map<UUID, std::optional<EntitySnapshot>> Patches;
            std::map<UUID, std::vector<UUID>> AttachmentOrder;
            void CaptureOrder(const Scene& scene);
            void Materialize();
        };
        std::shared_ptr<Baseline> m_Baseline = std::make_shared<Baseline>();
        Baseline& Writable();
        uint64_t                                      m_Version = 0, m_SavedVersion = 0, m_NextVersion = 1;
    };

    // A short name for the change between two snapshots, e.g. "Move Camera".
    std::string DescribeChange(const SceneSnapshot& before, const SceneSnapshot& after);
} // namespace Kans
