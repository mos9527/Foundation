#pragma once
#include <Scripting/Package.hpp>
#include <algorithm>
#include <map>
#include "TimelineEvaluator.hpp"
#include "Document.hpp"
#include "ScriptScene.hpp"
#include "ImmediateUI.hpp"
#include "TimelineView.hpp"

namespace Editor
{
    struct ScriptAction
    {
        std::string id, title;
        int callback{};
    };
    struct ScriptPanel : ScriptAction
    {
        bool open{}, immediate{};
        PanelMount mount{};
        ImmediateUI ui;
        bool faulted{}, menuBar{};
    };
    struct ScriptCommand : ScriptAction
    {
        std::string addMenuLabel;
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
        mutable int index{-1};
        SceneLight* Resolve(SceneData& scene, uint64_t documentGeneration) const;
    };
    struct ScriptLightGroup
    {
        enum Property { IntensityScale, Type, Size } property;
        std::vector<ScriptLightRef> targets;
        struct Value
        {
            float first{};
            bool available{}, mixed{};
        };
        Value Read(SceneData& scene, uint64_t generation, int axis = 0) const;
        bool Set(SceneData& scene, uint64_t generation, float value, int axis = 0) const;
    };
    struct PanelItem
    {
        std::string text;
        int command{-1};
        ScriptLightRef power{};
        uint64_t component{};
        String field;
        Optional<ScriptDistanceSlider> distance;
        Optional<ScriptLightGroup> lightGroup;
    };
    struct TimelineTransport
    {
        float begin{}, end{}, time{};
        bool playing{}, looping{};
        bool contributing{true};
        float rewind{};
        void Seek(double seconds)
        {
            contributing = true;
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
        bool readOnly{};
        ProjectLibrary* library{};
        uint64_t iconAtlas{};
        Optional<TimelineView> animation;
        ObjectPicker* objectPicker{};
    };

    class ScriptPackage
    {
    public:
        static bool Load(std::unique_ptr<ScriptPackage>& active, const char* path, std::string& error,
                         bool timeline = false);
        bool TimelineFaulted() const { return timelineFaulted; }
        bool EvaluateTimeline(SceneData& scene, float time, int soloClip, std::string& error,
                              TimelinePlayers* players = nullptr, double dt = 0);
        const std::string& Entry() const { return vm.Entry(); }
        const std::string& ScopeName() const { return vm.Name(); }
        std::span<const ScriptCommand> Commands() const { return commands; }
        std::span<const ScriptComponent> Schemas() const { return schemas; }
        std::span<ScriptPanel> Panels() { return panels; }
        std::span<const ScriptInspector> Inspectors() const { return inspectors; }
        bool Run(size_t command, ScriptContext& context, DocumentHistory& history, std::string& error,
                 int* createdRoot = nullptr);
        bool Evaluate(std::string_view source, ScriptContext& context, DocumentHistory& history, std::string& error,
                      int* createdRoot = nullptr);
        bool DrawImmediate(size_t panel, ScriptContext& context, DocumentHistory& history, std::string& error,
                           int* createdRoot = nullptr);
        bool Describe(size_t panel, ScriptContext context, std::vector<PanelItem>& items, std::string& error);
        bool DescribeInspector(size_t inspector, ScriptContext context, std::vector<PanelItem>& items,
                               std::string& error);
        bool BuildGizmos(ScriptContext context, std::vector<GizmoLine>& lines, std::string& error, bool append = false);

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
            std::vector<ScriptComponent> added;
            struct FieldWrite
            {
                uint64_t component;
                ScriptField field;
                std::vector<BoneBinding> bones;
            };
            std::vector<FieldWrite> fields;
            struct MixerWrite
            {
                uint64_t component;
                AnimatorSettings settings;
            };
            std::vector<MixerWrite> mixers;
        };
        friend class ScriptHost;
        void RestorePanels(const ScriptPackage* previous);
        struct Bindings;
        bool DescribeUI(const ScriptAction& action, ScriptContext& context, std::vector<PanelItem>& items,
                        std::string& error);
        float ReadPower(uint64_t id, float power) const;
        bool Invoke(const ScriptAction& action, ScriptContext& ctx, std::string& error);
        // Both consume the Lua function at the top of the VM stack.
        bool Call(lua_CFunction dispatch, const char* name, ScriptContext& ctx, std::string& error);
        bool RunChunk(lua_CFunction dispatch, const char* name, ScriptContext& ctx, DocumentHistory& history,
                      std::string& error, int* createdRoot);
        std::vector<ScriptCommand> commands;
        std::vector<ScriptPanel> panels;
        std::vector<ScriptGizmo> gizmos;
        std::vector<ScriptInspector> inspectors;
        std::vector<Edit> edits;
        AnimatorSettings mixerScratch; // Never commit a partially decoded Lua table.
        std::vector<ScriptComponent> schemas;
        DocumentHistory* history{};
        std::vector<PanelItem>* drawing{};
        ImmediateUI* immediate{};
        std::vector<GizmoLine>* overlay{};
        std::vector<float3> points;
        ScriptContext* context{};
        uint64_t serial{}, invocation{}, transaction{};
        bool registering{true};
        std::unique_ptr<TimelineEvaluator> timeline;
        bool timelineFaulted{};
        Foundation::Scripting::Package vm;
    };

    enum class PackageID
    {
        Timeline,
        TriLight,
        Animator,
        Project
    };

    class ScriptHost
    {
    public:
        bool Load(PackageID id, const char* entry, std::string& error);
        ScriptPackage* Find(PackageID id) const;
        const auto& Packages() const { return packages; }
        bool Evaluate(SceneData& scene, float time, int soloClip, TimelinePlayers* players = nullptr, double dt = 0);

    private:
        std::map<PackageID, std::unique_ptr<ScriptPackage>> packages;
    };
} // namespace Editor
