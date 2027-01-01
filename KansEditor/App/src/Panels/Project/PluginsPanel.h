#pragma once
#include <future>
#include "KansEditorCore/Plugin/PluginBuild.h"
#include "KansEditorCore/Plugin/PluginSettings.h"
#include "KansEditorCore/Plugin/PluginStatus.h"
namespace Kans
{
    class PluginsPanel
    {
    public:
        void Bind(const std::filesystem::path& file, const PluginHost* host = nullptr);
        ~PluginsPanel();
        void                                            Draw();
        void                                            Poll();
        void                                            OpenSource(const ScriptBuild::Diagnostic& diagnostic);
        std::function<void(const ScriptBuild::Result&)> Report;
        std::function<void()>                           Restart, CloseForDebug;
        PluginSettings&                                 Settings() { return m_Settings; }

    private:
        void          DrawNewPlugin();
        void          Start(std::vector<DiscoveredPlugin> plugins, bool generate);
        void          DrawOutput();
        void          Stop();
        void          DrawTools();
        void          DrawCard(const DiscoveredPlugin& plugin, const PluginStatus& status, bool available);
        PluginSession m_Session;
        std::map<std::string, PluginStatus>         m_States;
        std::optional<std::pair<std::string, bool>> m_Toggle;
        double                                      m_Refresh = 0;
        std::future<PluginBuild::Tools>             m_Detect;
        PluginBuild::Tools                          m_Tools;
        std::string                                 m_Problem;
        bool                                        m_Checked = false;
        std::shared_ptr<ScriptBuild::Cancellation>  m_Cancel;
        std::mutex                                  m_Lock;
        std::string                                 m_Pending, m_Output;
        std::filesystem::path                       m_Solution;
        bool                                        m_Cancelled = false;
        bool                                        m_DebugReady = false;
        std::future<ScriptBuild::Result>            m_Work;
        NewPlugin                                   m_New;
        PluginSettings                              m_Settings;
        std::string                                 m_Status;
    };
} // namespace Kans
