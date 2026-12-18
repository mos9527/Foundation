#pragma once
#include <Scripting/Package.hpp>
#include <algorithm>
#include "TimelineEvaluator.hpp"
#include "Document.hpp"
#include "ScriptScene.hpp"
#include "ImmediateUI.hpp"
#include "TimelineView.hpp"

namespace Editor
{
    struct ScriptAction
    {
        String id, title;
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
        String addMenuLabel;
    };
    struct ScriptGizmo : ScriptAction
    {
        bool faulted{};
    };
    struct ScriptInspector : ScriptAction
    {
        String tag;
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
        Vector<ScriptLightRef> targets{GLOBAL_ALLOC};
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
        String text;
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
        static bool Load(UniquePtr<ScriptPackage>& active, const char* path, String& error,
                         bool timeline = false);
        bool TimelineFaulted() const { return timelineFaulted; }
        bool EvaluateTimeline(SceneData& scene, float time, int soloClip, String& error,
                              TimelinePlayers* players = nullptr, double dt = 0);
        const String& Entry() const { return vm.Entry(); }
        const String& ScopeName() const { return vm.Name(); }
        Span<const ScriptCommand> Commands() const { return commands; }
        Span<const ScriptComponent> Schemas() const { return schemas; }
        Span<ScriptPanel> Panels() { return panels; }
        Span<const ScriptInspector> Inspectors() const { return inspectors; }
        bool Run(size_t command, ScriptContext& context, DocumentHistory& history, String& error,
                 int* createdRoot = nullptr);
        bool Evaluate(StringView source, ScriptContext& context, DocumentHistory& history, String& error,
                      int* createdRoot = nullptr);
        bool DrawImmediate(size_t panel, ScriptContext& context, DocumentHistory& history, String& error,
                           int* createdRoot = nullptr);
        bool Describe(size_t panel, ScriptContext context, Vector<PanelItem>& items, String& error);
        bool DescribeInspector(size_t inspector, ScriptContext context, Vector<PanelItem>& items,
                               String& error);
        bool BuildGizmos(ScriptContext context, Vector<GizmoLine>& lines, String& error, bool append = false);

    private:
        struct Write
        {
            ScriptLightRef light;
            float power;
        };
        struct Edit
        {
            String label;
            Vector<Write> writes{GLOBAL_ALLOC};
            Vector<ScriptNode> nodes{GLOBAL_ALLOC};
            Vector<ScriptComponent> added{GLOBAL_ALLOC};
            struct FieldWrite
            {
                uint64_t component;
                ScriptField field;
                Vector<BoneBinding> bones{GLOBAL_ALLOC};
            };
            Vector<FieldWrite> fields{GLOBAL_ALLOC};
            struct MixerWrite
            {
                uint64_t component;
                AnimatorSettings settings;
            };
            Vector<MixerWrite> mixers{GLOBAL_ALLOC};
        };
        friend class ScriptHost;
        void RestorePanels(const ScriptPackage* previous);
        struct Bindings;
        bool DescribeUI(const ScriptAction& action, ScriptContext& context, Vector<PanelItem>& items,
                        String& error);
        float ReadPower(uint64_t id, float power) const;
        bool Invoke(const ScriptAction& action, ScriptContext& ctx, String& error);
        // Both consume the Lua function at the top of the VM stack.
        bool Call(lua_CFunction dispatch, const char* name, ScriptContext& ctx, String& error);
        bool RunChunk(lua_CFunction dispatch, const char* name, ScriptContext& ctx, DocumentHistory& history,
                      String& error, int* createdRoot);
        Vector<ScriptCommand> commands{GLOBAL_ALLOC};
        Vector<ScriptPanel> panels{GLOBAL_ALLOC};
        Vector<ScriptGizmo> gizmos{GLOBAL_ALLOC};
        Vector<ScriptInspector> inspectors{GLOBAL_ALLOC};
        Vector<Edit> edits{GLOBAL_ALLOC};
        AnimatorSettings mixerScratch; // Never commit a partially decoded Lua table.
        Vector<ScriptComponent> schemas{GLOBAL_ALLOC};
        DocumentHistory* history{};
        Vector<PanelItem>* drawing{};
        ImmediateUI* immediate{};
        Vector<GizmoLine>* overlay{};
        Vector<float3> points{GLOBAL_ALLOC};
        ScriptContext* context{};
        uint64_t serial{}, invocation{}, transaction{};
        bool registering{true};
        UniquePtr<TimelineEvaluator> timeline;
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
        bool Load(PackageID id, const char* entry, String& error);
        ScriptPackage* Find(PackageID id) const;
        const auto& Packages() const { return packages; }
        bool Evaluate(SceneData& scene, float time, int soloClip, TimelinePlayers* players = nullptr, double dt = 0);

    private:
        Map<PackageID, UniquePtr<ScriptPackage>> packages{GLOBAL_ALLOC};
    };
} // namespace Editor
