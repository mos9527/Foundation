#pragma once
#include <algorithm>
#include <Scripting/Package.hpp>
#include "Document.hpp"
#include "ScriptScene.hpp"

namespace Editor
{
    struct ScriptAction
    {
        std::string id, title;
        int callback{};
    };
    struct ScriptPanel : ScriptAction
    {
        bool open{};
    };
    struct ScriptGizmo : ScriptAction
    {
        bool faulted{};
    };
    struct ScriptInspector : ScriptAction
    {
        std::string tag;
        bool faulted{};
    };
    struct ScriptLightRef
    {
        uint64_t generation{}, id{};
        SceneLight* Resolve(SceneData& scene, uint64_t documentGeneration) const;
    };
    struct PanelItem
    {
        std::string text;
        int command{-1};
        ScriptLightRef power{};
    };
    struct TimelineTransport
    {
        float begin{}, end{}, time{};
        bool playing{};
        void Seek(double seconds)
        {
            time = float(std::clamp(seconds, double(begin), double(end)));
            playing = false;
        }
    };
    struct ScriptContext
    {
        SceneData& scene;
        uint64_t generation;
        int selected;
        Optional<TimelineTransport> transport;
    };

    class ScriptPackage
    {
    public:
        static bool Load(std::unique_ptr<ScriptPackage>& active, const char* path, std::string& error);
        const std::string& Entry() const { return vm.Entry(); }
        std::span<const ScriptAction> Commands() const { return commands; }
        std::span<ScriptPanel> Panels() { return panels; }
        std::span<const ScriptInspector> Inspectors() const { return inspectors; }
        bool Run(size_t command, ScriptContext& context, DocumentHistory& history, std::string& error,
                 int* createdRoot = nullptr);
        bool Describe(size_t panel, ScriptContext context, std::vector<PanelItem>& items, std::string& error);
        bool DescribeInspector(size_t inspector, ScriptContext context, std::vector<PanelItem>& items,
                               std::string& error);
        bool BuildGizmos(ScriptContext context, std::vector<GizmoLine>& lines, std::string& error);

    private:
        struct Write
        {
            ScriptLightRef light;
            float power;
        };
        struct Edit
        {
            std::string label;
            std::vector<Write> writes;
            std::vector<ScriptNode> nodes;
        };
        struct Bindings;
        bool DescribeUI(const ScriptAction& action, ScriptContext& context, std::vector<PanelItem>& items,
                        std::string& error);
        float ReadPower(const SceneLight& light) const;
        bool Invoke(const ScriptAction& action, ScriptContext& ctx, std::string& error);
        std::vector<ScriptAction> commands;
        std::vector<ScriptPanel> panels;
        std::vector<ScriptGizmo> gizmos;
        std::vector<ScriptInspector> inspectors;
        std::vector<Edit> edits;
        std::vector<PanelItem>* drawing{};
        std::vector<GizmoLine>* overlay{};
        std::vector<float3> points;
        ScriptContext* context{};
        int callback{};
        uint64_t serial{}, invocation{}, transaction{};
        bool registering{true};
        Foundation::Scripting::Package vm;
    };
} // namespace Editor
