#pragma once
#include "Document.hpp"
#include "ImmediateUI.hpp"
#include "PlayAudio.hpp"
#include "TimelineEvaluator.hpp"
#include <Physics/JoltPhysicsWorld.hpp>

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
        Vector<Line> lines{GLOBAL_ALLOC};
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
            String name, key, label;
            Vector<String> buttons{GLOBAL_ALLOC};
            String negative, positive, axis;
            bool pressed{}, framePressed{}, down{};
            float value{};
        };
        SceneData& world;
        TimelinePlayers players;
        int SampledClip() const { return soloClip; }
        float SampleTime() const { return lastSample; }
        bool paused{}, needsPublish{true};
        uint64_t ticks{};
        String status;
        struct ViewOptions
        {
            bool captureMouse{}, realtimePT{};
            Optional<bool> autoExposure;
        } viewOptions;
        Span<const Action> Actions() const { return actions; }
        void SetInput(size_t action, bool down, bool pressed);
        void AddPointerDelta(float dx, float dy, float wheel)
        {
            framePointerDelta += float3(dx, dy, wheel);
            pointerDelta += float3(dx, dy, wheel);
        }
        void SetAxis(size_t action, float value);
        void ClearInput();
        bool Start(DocumentImage const& snapshot, Span<const std::filesystem::path> runtimeEntries,
                   String& error, std::filesystem::path const& packageRoot = {},
                   ProjectLibrary* library = nullptr);
        bool Advance(double elapsed, bool step, String& error);
        bool DrawGizmos(GameGizmoFrame& frame, float x, float y, float width, float height, String& error);
        bool HasBody(int node) const { return size_t(node) < bodies.size() && bodies[node].has_value(); }
        bool SetLocalPose(int node, Transform const& pose, String& error);
        bool SetBodyPose(int node, Foundation::Physics::PhysicsBodyPose const& pose, String& error);

        // Temporarily expose the presentation matrices to existing scene consumers.
        class RenderPose
        {
        public:
            explicit RenderPose(PlaySession* session);
            ~RenderPose();
            RenderPose(RenderPose const&) = delete;
            RenderPose& operator=(RenderPose const&) = delete;

        private:
            PlaySession* session;
        };

    private:
        AudioWorld audio;
        static void InstallAudio(lua_State* L);
        static int NodeAudio(lua_State* L);
        static int ControlAudio(lua_State* L);
        Vector<Action> actions{GLOBAL_ALLOC};
        // Frame callbacks and fixed ticks consume the same input at independent rates.
        float3 pointerDelta{0}, framePointerDelta{0};
        bool inFrameUpdate{};
        struct Body
        {
            Foundation::Physics::PhysicsBodyHandle handle;
            Foundation::Physics::PhysicsShapeHandle shape;
            Foundation::Physics::PhysicsBodyPose spawn, previous, current;
            float3 scale;
            bool dynamic;
            float3 RenderPosition(float alpha) const
            {
                return previous.position == current.position ? current.position
                                                             : mix(previous.position, current.position, alpha);
            }
        };
        UniquePtr<Foundation::Physics::JoltPhysicsWorld> physics;
        // Native bodies must leave the simulation before the owning world is released.
        struct Cape;
        Vector<SharedPtr<Cape>> capes{GLOBAL_ALLOC};
        static int CreateCape(lua_State* L);
        static int CapeWind(lua_State* L);
        static int ResetCape(lua_State* L);
        bool AddCape(int node, int columns, String& error);
        bool UpdateCapes(bool beforeStep, String& error);
        // Indexed by scene node. Empty slots inherit the evaluated hierarchy.
        Vector<Optional<Body>> bodies{GLOBAL_ALLOC};
        struct RenderNode
        {
            int node, source; // Self for a body, another body for translation only, -1 for a child.
            mat4 saved;
        };
        Vector<RenderNode> renderNodes{GLOBAL_ALLOC};
        HashMap<int, int> positionSources{GLOBAL_ALLOC};
        bool interpolating{};
        void BuildRenderNodes();
        void SnapInterpolation();
        float RenderAlpha() const;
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
        static int RenderPosition(lua_State* L);
        static int InterpolatePosition(lua_State* L);
        static int Velocity(lua_State* L);
        static int SetVelocity(lua_State* L);
        static int ResetBody(lua_State* L);
        Body& CheckBody(lua_State* L, bool dynamicOnly = false);
        bool AddBody(int index, bool sphere, Foundation::Physics::PhysicsMotionType motion, bool sensor, float3 size,
                     String& error);
        static int NodeBody(lua_State* L);
        struct Motion
        {
            struct Part
            {
                int clip;
                double weight;
            };
            Vector<Part> parts{GLOBAL_ALLOC};
            double phase{}, duration{};
            void Advance(double seconds, bool loop);
            void Sample(SceneData const& scene, double weight, Vector<ClipSample>& samples) const;
        };
        struct Animator
        {
            struct Layer
            {
                AnimationLayer settings;
                int clip;
                Vector<float> weights{GLOBAL_ALLOC};
            };
            Vector<BlendNode> tree{GLOBAL_ALLOC};
            Vector<Layer> layers{GLOBAL_ALLOC};
            bool usingTree{};
            void MixTree(const SceneData& scene);
            Motion current, outgoing, pending;
            Vector<ClipSample> interrupted{GLOBAL_ALLOC};
            double speed{1}, fade{}, elapsed{};
            bool playing{}, loop{true}, contributing{};
            int initial{-1};
            HashMap<uint64_t, int> bindings{GLOBAL_ALLOC};
            void Play(int clip, const SceneData& scene, double transition, double phase);
        };
        Map<uint64_t, Animator> animators{GLOBAL_ALLOC};
        HashMap<uint64_t, int> clipIndices{GLOBAL_ALLOC};
        int ResolveMotion(Animator& state, uint64_t owner, uint64_t clip);
        Vector<ClipSample> gameplaySamples{GLOBAL_ALLOC};
        bool StartAnimators(String& error);
        void SampleAnimators(double dt);
        static void InstallAnimator(lua_State* L);
        static int NodeAnimator(lua_State* L);
        static int BonePosition(lua_State* L);
        static int ControlAnimator(lua_State* L);
        static int ControlIK(lua_State* L);
        static int NodePosition(lua_State* L);
        static int ShapeWeights(lua_State* L, bool list, bool write);
        static int SetNodePose(lua_State* L);
        static int RayCast(lua_State* L);
        Vector<uint8_t> simulated{GLOBAL_ALLOC};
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
        Vector<Instance> instances{GLOBAL_ALLOC};
        HashMap<uint64_t, int> nodeIndices{GLOBAL_ALLOC};
        Vector<int> bodyNodes{GLOBAL_ALLOC};
        Vector<Vector<size_t>> nodeBehaviours{GLOBAL_ALLOC};
        enum class ComponentQuery { FirstOnNode, AllOnNode, AllInScene };
        static int QueryComponents(lua_State* L, ComponentQuery query);
        static int FindNodes(lua_State* L);
        bool behavioursReady{}, startingBehaviours{};
        Vector<UniquePtr<Runtime>> runtimes{GLOBAL_ALLOC};
        Foundation::Scripting::Package gameplay;
        bool StartBehaviours(ProjectLibrary* library, String& error);
        bool Callback(Instance const& instance, char const* method, String& error, double dt = 0,
                      Foundation::Physics::PhysicsContact const* contact = nullptr, int other = -1,
                      bool reverse = false);
        bool DeliverContacts(String& error);
        bool AddBodies(StringView tag, bool sphere, bool dynamic, String& error);
        bool StepPhysics(String& error);
        void PublishTransforms();
        TimelineEvaluator timeline;
        Foundation::Scripting::Package timelineVM;
        bool Evaluate(String& error, double dt = 0);
    };
} // namespace Editor
