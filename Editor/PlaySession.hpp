#pragma once
#include "Document.hpp"
#include "ImmediateUI.hpp"
#include "PlayAudio.hpp"
#include "TimelineEvaluator.hpp"
#include <Physics/JoltPhysicsWorld.hpp>
#include <optional>

namespace Editor
{
    struct GameGizmoFrame
    {
        struct Line
        {
            float3 a, b;
            uint32_t color;
            bool depthTest;
        };
        std::vector<Line> lines;
        mat4 view{1}, projection{1};
        uint32_t lens{};
        float nearClip{}, aspect{1};
    };

    // The host supplies an empty world, elapsed time and input edges.
    class PlaySession
    {
    public:
        explicit PlaySession(SceneData& world) : world(world) {}
        // Lua closures retain this host address for the session's lifetime.
        PlaySession(PlaySession const&) = delete;
        PlaySession& operator=(PlaySession const&) = delete;
        static constexpr double tickSeconds = 1.0 / 60.0;
        struct Action
        {
            std::string name, key, label;
            std::vector<std::string> buttons;
            std::string negative, positive, axis;
            bool pressed{}, framePressed{}, down{};
            float value{};
        };
        SceneData& world;
        TimelinePlayers players;
        int SampledClip() const { return soloClip; }
        float SampleTime() const { return lastSample; }
        bool paused{}, needsPublish{true};
        uint64_t ticks{};
        std::string status;
        struct ViewOptions
        {
            bool captureMouse{}, realtimePT{};
            std::optional<bool> autoExposure;
        } viewOptions;
        std::span<const Action> Actions() const { return actions; }
        void SetInput(size_t action, bool down, bool pressed);
        void AddPointerDelta(float dx, float dy, float wheel)
        {
            framePointerDelta += float3(dx, dy, wheel);
            pointerDelta += float3(dx, dy, wheel);
        }
        void SetAxis(size_t action, float value);
        void ClearInput();
        bool Start(DocumentImage const& snapshot, const std::vector<std::filesystem::path>& runtimeEntries,
                   std::string& error, std::filesystem::path const& packageRoot = {},
                   ProjectLibrary* library = nullptr);
        bool Advance(double elapsed, bool step, std::string& error);
        bool DrawGizmos(GameGizmoFrame& frame, float x, float y, float width, float height, std::string& error);
        bool HasBody(int node) const { return size_t(node) < bodies.size() && bodies[node].has_value(); }
        bool SetLocalPose(int node, Transform const& pose, std::string& error);
        bool SetBodyPose(int node, Foundation::Physics::PhysicsBodyPose const& pose, std::string& error);

    private:
        AudioWorld audio;
        static void InstallAudio(lua_State* L);
        static int NodeAudio(lua_State* L);
        static int ControlAudio(lua_State* L);
        std::vector<Action> actions;
        // Frame callbacks and fixed ticks consume the same input at independent rates.
        float3 pointerDelta{0}, framePointerDelta{0};
        bool inFrameUpdate{};
        struct Body
        {
            Foundation::Physics::PhysicsBodyHandle handle;
            Foundation::Physics::PhysicsShapeHandle shape;
            Foundation::Physics::PhysicsBodyPose spawn;
            float3 scale;
            bool dynamic;
        };
        std::unique_ptr<Foundation::Physics::JoltPhysicsWorld> physics;
        // Indexed by scene node. Empty slots inherit the evaluated hierarchy.
        std::vector<std::optional<Body>> bodies;
        int soloClip{-1};
        float clipStart{}, clipEnd{}, lastSample{-1};
        double remainder{};
        bool started{};
        // Close Lua (including finalizers) while the bound world and action table are still alive.
        struct Runtime
        {
            int tick{LUA_NOREF};
            Foundation::Scripting::Package vm;
        };
        Runtime* loadingRuntime{};
        static int Install(lua_State* L);
        static PlaySession& Host(lua_State* L);
        static int BindAction(lua_State* L);
        static int BindAxis(lua_State* L);
        static int Axis(lua_State* L);
        static int RegisterAction(lua_State* L, bool axis);
        static int Pressed(lua_State* L);
        static int Down(lua_State* L);
        static int ReadAction(lua_State* L, bool held);
        static int SetStatus(lua_State* L);
        static int OnTick(lua_State* L);
        static int BoundLights(lua_State* L);
        static int GetPower(lua_State* L);
        static int SetPower(lua_State* L);
        static void InstallPhysics(lua_State* L);
        static int CreateBodies(lua_State* L);
        static int Position(lua_State* L);
        static int Velocity(lua_State* L);
        static int SetVelocity(lua_State* L);
        static int ResetBody(lua_State* L);
        Body& CheckBody(lua_State* L, bool dynamicOnly = false);
        bool AddBody(int index, bool sphere, Foundation::Physics::PhysicsMotionType motion, bool sensor, float3 size,
                     std::string& error);
        static int NodeBody(lua_State* L);
        struct Motion
        {
            struct Part
            {
                int clip;
                double weight;
            };
            std::vector<Part> parts;
            double phase{}, duration{};
            void Advance(double seconds, bool loop);
            void Sample(SceneData const& scene, double weight, std::vector<ClipSample>& samples) const;
        };
        struct Animator
        {
            struct Layer
            {
                AnimationLayer settings;
                int clip;
                std::vector<float> weights;
            };
            std::vector<BlendNode> tree;
            std::vector<Layer> layers;
            bool usingTree{};
            void MixTree(const SceneData& scene);
            Motion current, outgoing, pending;
            std::vector<ClipSample> interrupted;
            double speed{1}, fade{}, elapsed{};
            bool playing{}, loop{true}, contributing{};
            int initial{-1};
            std::unordered_map<uint64_t, int> bindings;
            void Play(int clip, const SceneData& scene, double transition, double phase);
        };
        std::map<uint64_t, Animator> animators;
        std::unordered_map<uint64_t, int> clipIndices;
        int ResolveMotion(Animator& state, uint64_t owner, uint64_t clip);
        std::vector<ClipSample> gameplaySamples;
        bool StartAnimators(std::string& error);
        void SampleAnimators(double dt);
        static void InstallAnimator(lua_State* L);
        static int NodeAnimator(lua_State* L);
        static int BonePosition(lua_State* L);
        static int ControlAnimator(lua_State* L);
        static int ControlIK(lua_State* L);
        static int NodePosition(lua_State* L);
        static int SetNodePose(lua_State* L);
        static int RayCast(lua_State* L);
        std::vector<uint8_t> simulated;
        static void PushClip(lua_State* L, uint64_t id);
        static int NodeTimeline(lua_State* L);
        static int ControlTimeline(lua_State* L);
        struct Instance
        {
            size_t component;
            int node, ref, prototype;
            String type;
        };
        ImmediateUI gizmos;
        void RequireUpdate(lua_State* L) const;
        std::vector<Instance> instances;
        std::unordered_map<uint64_t, int> nodeIndices;
        std::vector<int> bodyNodes;
        std::vector<std::vector<size_t>> nodeBehaviours;
        enum class ComponentQuery { FirstOnNode, AllOnNode, AllInScene };
        static int QueryComponents(lua_State* L, ComponentQuery query);
        static int FindNodes(lua_State* L);
        bool behavioursReady{}, startingBehaviours{};
        std::vector<std::unique_ptr<Runtime>> runtimes;
        Foundation::Scripting::Package gameplay;
        bool StartBehaviours(ProjectLibrary* library, std::string& error);
        bool Callback(Instance const& instance, char const* method, std::string& error, double dt = 0,
                      Foundation::Physics::PhysicsContact const* contact = nullptr, int other = -1,
                      bool reverse = false);
        bool DeliverContacts(std::string& error);
        bool AddBodies(std::string_view tag, bool sphere, bool dynamic, std::string& error);
        bool PublishTransforms(std::string& error);
        TimelineEvaluator timeline;
        Foundation::Scripting::Package timelineVM;
        bool Evaluate(std::string& error, double dt = 0);
    };
} // namespace Editor
