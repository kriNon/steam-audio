//
// Copyright 2017-2023 Valve Corporation.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//

#include "SteamAudioSceneSubsystem.h"

#include "Async/TaskGraphInterfaces.h"
#include "Chaos/Convex.h"
#include "Chaos/HeightField.h"
#include "Chaos/TriangleMeshImplicitObject.h"
#include "Components/BrushComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/LineBatchComponent.h"
#include "Components/ShapeComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "Hash/xxhash.h"
#include "HAL/IConsoleManager.h"
#include "LandscapeHeightfieldCollisionComponent.h"
#include "LandscapeProxy.h"
#include "Materials/MaterialInstance.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "PhysicsEngine/BodySetup.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "SteamAudioCommon.h"
#include "SteamAudioDynamicObjectComponent.h"
#include "SteamAudioGeometryComponent.h"
#include "SteamAudioManager.h"
#include "SteamAudioSettings.h"
#include "SteamAudioStaticMeshActor.h"
#include "Tasks/Task.h"
#include "UObject/UObjectIterator.h"

CSV_DECLARE_CATEGORY_EXTERN(SteamAudio);

namespace SteamAudio {

static TAutoConsoleVariable<bool> CVarDrawGeometry(TEXT("SteamAudio.DrawGeometry"), false,
    TEXT("Draws the geometry that sound is traced against, within 30 m of the listener. Green: static, orange: moving."));

/** Collision settles over a few frames when something spawns or streams in, so wait this long before building it. */
static constexpr double SettleSeconds = 0.25;
static constexpr double MaxSettleSeconds = 2.0;
/** How often moving geometry is updated. Sound doesn't need every frame, and each update rebuilds the top-level BVH. */
static constexpr double UpdateInterval = 0.05;
/** Objects smaller than this in every direction don't block sound: it bends around them. */
static constexpr double MinSizeCm = 100.0;
static constexpr int32 Transparent = -1;

// ---------------------------------------------------------------------------------------------------------------------
// Meshes
// ---------------------------------------------------------------------------------------------------------------------

/** Geometry in the space of the body it belongs to. Filled in on a worker thread; read-only once bReady is set. */
struct FCollisionMesh
{
    IPLScene SubScene = nullptr;
    int32 NumTriangles = 0;
    double BuildMs = 0.0;
    std::atomic<bool> bReady = false;
#if ENABLE_DRAW_DEBUG
    TArray<FVector3f> Vertices;
    TArray<FIntVector> Triangles;
#endif

    ~FCollisionMesh() { iplSceneRelease(&SubScene); }
};

using FCollisionMeshPtr = TSharedPtr<FCollisionMesh, ESPMode::ThreadSafe>;

/** One collision shape. Holds references to the physics geometry, which is immutable, so workers can read it. */
struct FCollisionShape
{
    Chaos::FConvexPtr Convex;
    Chaos::FTriangleMeshImplicitObjectPtr TriangleMesh;
    Chaos::FHeightFieldPtr HeightField;
    /** For boxes: half extents. For spheres and capsules: radius, radius, half height including the caps. */
    FVector HalfExtents = FVector::ZeroVector;
    bool bRound = false;
    FTransform ShapeToComponent;
    FTransform ComponentToBody;
    /** Index into the material list. One per section for triangle meshes, otherwise a single entry. */
    TArray<int32, TInlineAllocator<4>> Materials;
};

struct FMeshInput
{
    TArray<FCollisionShape> Shapes;
    TArray<IPLMaterial> Materials;
};

class FMeshBuilder
{
public:
    static void Build(const FMeshInput& Input, FCollisionMesh& Mesh)
    {
        const double StartTime = FPlatformTime::Seconds();
        FMeshBuilder Builder;
        for (const FCollisionShape& Shape : Input.Shapes)
        {
            Builder.AddShape(Shape);
        }
        if (Builder.Triangles.Num() > 0)
        {
            IPLStaticMeshSettings Settings{};
            Settings.numVertices = Builder.Vertices.Num();
            Settings.numTriangles = Builder.Triangles.Num();
            Settings.numMaterials = Input.Materials.Num();
            Settings.vertices = Builder.Vertices.GetData();
            Settings.triangles = Builder.Triangles.GetData();
            Settings.materialIndices = Builder.MaterialIndices.GetData();
            Settings.materials = const_cast<IPLMaterial*>(Input.Materials.GetData());

            // A scene that gets instanced can hold only one mesh: the materials of any others are ignored.
            IPLStaticMesh StaticMesh = nullptr;
            const IPLerror Status = iplStaticMeshCreate(Mesh.SubScene, &Settings, &StaticMesh);
            if (Status == IPL_STATUS_SUCCESS)
            {
                iplStaticMeshAdd(StaticMesh, Mesh.SubScene);
                iplSceneCommit(Mesh.SubScene);
                iplStaticMeshRelease(&StaticMesh);
                Mesh.NumTriangles = Builder.Triangles.Num();
            }
            else
            {
                UE_LOG(LogSteamAudio, Error, TEXT("Unable to create collision mesh. [%d]"), Status);
            }
        }
#if ENABLE_DRAW_DEBUG
        Mesh.Vertices.Reserve(Builder.Vertices.Num());
        for (const IPLVector3& Vertex : Builder.Vertices)
        {
            Mesh.Vertices.Add(FVector3f(ConvertVectorInverse(Vertex)));
        }
        Mesh.Triangles.Reserve(Builder.Triangles.Num());
        for (const IPLTriangle& Triangle : Builder.Triangles)
        {
            Mesh.Triangles.Emplace(Triangle.indices[0], Triangle.indices[1], Triangle.indices[2]);
        }
#endif
        Mesh.BuildMs = 1000.0 * (FPlatformTime::Seconds() - StartTime);
        Mesh.bReady = true;
    }

private:
    TArray<IPLVector3> Vertices;
    TArray<IPLTriangle> Triangles;
    TArray<int32> MaterialIndices;

    int32 AddVertex(const FCollisionShape& Shape, const FVector& Position)
    {
        return Vertices.Add(ConvertVector(Shape.ComponentToBody.TransformPosition(Shape.ShapeToComponent.TransformPosition(Position))));
    }

    void AddTriangle(int32 A, int32 B, int32 C, int32 Material)
    {
        Triangles.Add(IPLTriangle{ { A, B, C } });
        MaterialIndices.Add(Material);
    }

    void AddShape(const FCollisionShape& Shape)
    {
        if (Shape.TriangleMesh)
        {
            AddTriangleMesh(Shape);
        }
        else if (Shape.Materials[0] == Transparent)
        {
            return;
        }
        else if (Shape.Convex)
        {
            const Chaos::FConvex& Convex = *Shape.Convex;
            const int32 First = Vertices.Num();
            for (int32 Index = 0; Index < Convex.NumVertices(); ++Index)
            {
                AddVertex(Shape, FVector(Convex.GetVertex(Index)));
            }
            for (int32 Plane = 0; Plane < Convex.NumPlanes(); ++Plane)
            {
                for (int32 Corner = 2; Corner < Convex.NumPlaneVertices(Plane); ++Corner)
                {
                    AddTriangle(First + Convex.GetPlaneVertex(Plane, 0), First + Convex.GetPlaneVertex(Plane, Corner - 1),
                        First + Convex.GetPlaneVertex(Plane, Corner), Shape.Materials[0]);
                }
            }
        }
        else if (Shape.HeightField)
        {
            const Chaos::FHeightField& Field = *Shape.HeightField;
            const int32 Cols = Field.GetNumCols();
            const int32 Rows = Field.GetNumRows();
            const int32 First = Vertices.Num();
            for (int32 Index = 0; Index < Rows * Cols; ++Index)
            {
                AddVertex(Shape, Field.GetPointScaled(Index));
            }
            for (int32 Row = 0; Row + 1 < Rows; ++Row)
            {
                for (int32 Col = 0; Col + 1 < Cols; ++Col)
                {
                    if (!Field.IsHole(Col, Row))
                    {
                        const int32 Corner = First + Row * Cols + Col;
                        AddTriangle(Corner, Corner + 1, Corner + Cols + 1, Shape.Materials[0]);
                        AddTriangle(Corner, Corner + Cols + 1, Corner + Cols, Shape.Materials[0]);
                    }
                }
            }
        }
        else if (Shape.bRound)
        {
            AddCapsule(Shape);
        }
        else
        {
            const int32 First = Vertices.Num();
            for (int32 Corner = 0; Corner < 8; ++Corner)
            {
                AddVertex(Shape, Shape.HalfExtents * FVector(Corner & 1 ? 1 : -1, Corner & 2 ? 1 : -1, Corner & 4 ? 1 : -1));
            }
            static constexpr int32 Faces[6][4] = { { 0, 2, 3, 1 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 4, 6, 2 }, { 1, 3, 7, 5 } };
            for (const int32 (&Face)[4] : Faces)
            {
                AddTriangle(First + Face[0], First + Face[1], First + Face[2], Shape.Materials[0]);
                AddTriangle(First + Face[0], First + Face[2], First + Face[3], Shape.Materials[0]);
            }
        }
    }

    void AddTriangleMesh(const FCollisionShape& Shape)
    {
        const Chaos::FTriangleMeshImplicitObject& Source = *Shape.TriangleMesh;
        const int32 First = Vertices.Num();
        const uint32 NumSourceVertices = Source.Particles().Size();
        for (uint32 Index = 0; Index < NumSourceVertices; ++Index)
        {
            AddVertex(Shape, FVector(Source.Particles().GetX(Index)));
        }
        auto AddAll = [&](const auto& Elements)
        {
            for (int32 Index = 0; Index < Elements.Num(); ++Index)
            {
                const int32 Material = Shape.Materials[FMath::Min<int32>(Source.GetMaterialIndex(Index), Shape.Materials.Num() - 1)];
                if (Material != Transparent)
                {
                    AddTriangle(First + Elements[Index][0], First + Elements[Index][1], First + Elements[Index][2], Material);
                }
            }
        };
        if (Source.Elements().RequiresLargeIndices())
        {
            AddAll(Source.Elements().GetLargeIndexBuffer());
        }
        else
        {
            AddAll(Source.Elements().GetSmallIndexBuffer());
        }
    }

    /** Also covers spheres: a capsule without a cylinder. */
    void AddCapsule(const FCollisionShape& Shape)
    {
        constexpr int32 Sides = 8;
        constexpr int32 Rings = 6;
        const double Radius = Shape.HalfExtents.X;
        const double HalfCylinder = FMath::Max(Shape.HalfExtents.Z - Radius, 0.0);
        const int32 First = Vertices.Num();
        for (int32 Ring = 0; Ring < Rings; ++Ring)
        {
            const double Latitude = UE_DOUBLE_PI * (double(Ring) / (Rings - 1) - 0.5);
            const double Height = Radius * FMath::Sin(Latitude) + (Ring < Rings / 2 ? -HalfCylinder : HalfCylinder);
            for (int32 Side = 0; Side < Sides; ++Side)
            {
                const double Angle = UE_DOUBLE_TWO_PI * Side / Sides;
                AddVertex(Shape, FVector(Radius * FMath::Cos(Latitude) * FMath::Cos(Angle), Radius * FMath::Cos(Latitude) * FMath::Sin(Angle), Height));
            }
        }
        for (int32 Ring = 0; Ring + 1 < Rings; ++Ring)
        {
            for (int32 Side = 0; Side < Sides; ++Side)
            {
                const int32 A = First + Ring * Sides + Side;
                const int32 B = First + Ring * Sides + (Side + 1) % Sides;
                AddTriangle(A, B, B + Sides, Shape.Materials[0]);
                AddTriangle(A, B + Sides, A + Sides, Shape.Materials[0]);
            }
        }
    }
};

// ---------------------------------------------------------------------------------------------------------------------
// Scene contents
// ---------------------------------------------------------------------------------------------------------------------

/** A placed mesh. The scene is always updated with the complete list, so an update can be skipped or replaced. */
struct FPlacedMesh
{
    uint32 Id;
    FCollisionMeshPtr Mesh;
    IPLMatrix4x4 Transform;
};

/** Steam Audio's view of the placed meshes. Only touched while the simulation thread is idle or by that thread. */
class FPlacedMeshes
{
public:
    /** Runs on the simulation thread, holding the scene lock for writing. */
    void Apply(const TArray<FPlacedMesh>& Wanted, IPLScene& Scene, FSteamAudioManager& Manager)
    {
        bool bRemoved = Owner != Scene;
        for (const TPair<uint32, FInstance>& Pair : Instances)
        {
            const FPlacedMesh* Match = Wanted.FindByPredicate([&](const FPlacedMesh& Placed) { return Placed.Id == Pair.Key; });
            bRemoved |= !Match || Match->Mesh != Pair.Value.Mesh;
        }
        if (bRemoved && Instances.Num() > 0)
        {
            // Steam Audio reuses the ID of a released mesh without detaching it from Embree first, which makes the next
            // mesh with that ID invisible. So never release from a scene that stays in use: start a new one. That is
            // cheap because it only holds instances. Exported geometry lives in the scene itself, though, so if there
            // is any, keep the scene and the removed instances.
            IPLScene NewScene = nullptr;
            if (!Manager.HasExportedGeometry() && Manager.CreateEmptyScene(NewScene))
            {
                Reset();
                iplSceneRelease(&Scene);
                Scene = NewScene;
            }
            else
            {
                for (TPair<uint32, FInstance>& Pair : Instances)
                {
                    if (Owner == Scene)
                    {
                        iplInstancedMeshRemove(Pair.Value.Handle, Scene);
                    }
                    Retired.Add(Pair.Value);
                }
                Instances.Reset();
            }
        }
        Owner = Scene;

        for (const FPlacedMesh& Placed : Wanted)
        {
            if (FInstance* Instance = Instances.Find(Placed.Id))
            {
                iplInstancedMeshUpdateTransform(Instance->Handle, Scene, Placed.Transform);
                continue;
            }
            IPLInstancedMeshSettings Settings{};
            Settings.subScene = Placed.Mesh->SubScene;
            Settings.transform = Placed.Transform;
            FInstance Instance{ nullptr, Placed.Mesh };
            if (iplInstancedMeshCreate(Scene, &Settings, &Instance.Handle) == IPL_STATUS_SUCCESS)
            {
                iplInstancedMeshAdd(Instance.Handle, Scene);
                Instances.Add(Placed.Id, Instance);
            }
        }
    }

    void Reset()
    {
        for (TPair<uint32, FInstance>& Pair : Instances)
        {
            iplInstancedMeshRelease(&Pair.Value.Handle);
        }
        for (FInstance& Instance : Retired)
        {
            iplInstancedMeshRelease(&Instance.Handle);
        }
        Instances.Reset();
        Retired.Reset();
        Owner = nullptr;
    }

private:
    struct FInstance
    {
        IPLInstancedMesh Handle;
        FCollisionMeshPtr Mesh;
    };

    TMap<uint32, FInstance> Instances;
    TArray<FInstance> Retired;
    IPLScene Owner = nullptr;
};

/** Shared by all worlds, since there is only one scene. Reset when Steam Audio shuts down. */
static FPlacedMeshes GPlacedMeshes;

// ---------------------------------------------------------------------------------------------------------------------
// FSceneCollector
// ---------------------------------------------------------------------------------------------------------------------

/** Finds collision in one world and groups it into rigid bodies. Game thread only. */
class FSceneCollector
{
public:
    explicit FSceneCollector(UWorld& InWorld)
        : World(&InWorld)
    {
        for (TObjectIterator<UPrimitiveComponent> It; It; ++It)
        {
            if (It->GetWorld() == World && It->IsPhysicsStateCreated())
            {
                Add(**It);
            }
        }
        CreateHandle = UActorComponent::GlobalCreatePhysicsDelegate.AddRaw(this, &FSceneCollector::OnPhysicsCreated);
        DestroyHandle = UActorComponent::GlobalDestroyPhysicsDelegate.AddRaw(this, &FSceneCollector::OnPhysicsDestroyed);
        ShutDownHandle = FSteamAudioModule::GetManager().OnShutDown.AddRaw(this, &FSceneCollector::OnShutDown);
    }

    ~FSceneCollector()
    {
        UActorComponent::GlobalCreatePhysicsDelegate.Remove(CreateHandle);
        UActorComponent::GlobalDestroyPhysicsDelegate.Remove(DestroyHandle);
        FSteamAudioManager& Manager = FSteamAudioModule::GetManager();
        Manager.OnShutDown.Remove(ShutDownHandle);
        UE::Tasks::Wait(Builds);
        if (Active == this)
        {
            Active = nullptr;
            if (Manager.IsInitialized())
            {
                Manager.QueueSceneUpdate([&Manager](IPLScene& Scene) { GPlacedMeshes.Apply({}, Scene, Manager); });
            }
        }
        iplSourceRelease(&TraceSource);
        iplSimulatorRelease(&TraceSimulator);
    }

    void Tick()
    {
        FSteamAudioManager& Manager = FSteamAudioModule::GetManager();
        // With several game worlds in one process (Play In Editor with more than one client) the first one wins: they
        // show the same level, and there is only one scene.
        if (!Active)
        {
            Active = this;
        }
        if (Active != this || !Manager.IsInitialized())
        {
            return;
        }

        const double Now = FPlatformTime::Seconds();
        if (Now >= NextUpdate)
        {
            NextUpdate = Now + UpdateInterval;
            Regroup();
            StartBuilds(Manager, Now);
            PlaceMeshes(Manager);
        }
#if ENABLE_DRAW_DEBUG
        DrawGeometry(Manager, Now);
#endif
    }

    bool IsUpToDate() const
    {
        const FSteamAudioManager& Manager = FSteamAudioModule::GetManager();
        if (Active != this || !Manager.IsInitialized() || Manager.IsSceneUpdatePending())
        {
            return false;
        }
        for (const auto& Pair : Bodies)
        {
            if (Pair.Value->DirtyTime > 0.0 || Pair.Value->Building || !Pair.Value->bPlaced)
            {
                return false;
            }
        }
        return true;
    }

    void GetStats(int32& OutMeshes, int32& OutTriangles) const
    {
        OutMeshes = OutTriangles = 0;
        for (const auto& Pair : Bodies)
        {
            if (Pair.Value->bPlaced && Pair.Value->Mesh && Pair.Value->Mesh->NumTriangles > 0)
            {
                ++OutMeshes;
                OutTriangles += Pair.Value->Mesh->NumTriangles;
            }
        }
    }

    bool IsBlocked(const FVector& From, const FVector& To)
    {
        FSteamAudioManager& Manager = FSteamAudioModule::GetManager();
        if (!Manager.IsInitialized())
        {
            return false;
        }
        if (!TraceSimulator)
        {
            IPLSimulationSettings Settings = Manager.GetRealTimeSettings(IPL_SIMULATIONFLAGS_DIRECT);
            IPLSourceSettings SourceSettings{ IPL_SIMULATIONFLAGS_DIRECT };
            if (iplSimulatorCreate(Manager.GetContext(), &Settings, &TraceSimulator) != IPL_STATUS_SUCCESS ||
                iplSourceCreate(TraceSimulator, &SourceSettings, &TraceSource) != IPL_STATUS_SUCCESS)
            {
                return false;
            }
            iplSourceAdd(TraceSource, TraceSimulator);
        }

        FReadScopeLock Lock(Manager.GetSceneLock());
        iplSimulatorSetScene(TraceSimulator, Manager.GetScene());
        iplSimulatorCommit(TraceSimulator);
        IPLSimulationSharedInputs Shared{};
        Shared.listener.ahead = { 0, 0, -1 };
        Shared.listener.up = { 0, 1, 0 };
        Shared.listener.right = { 1, 0, 0 };
        IPLSimulationInputs Inputs{};
        Inputs.flags = IPL_SIMULATIONFLAGS_DIRECT;
        Inputs.directFlags = IPL_DIRECTSIMULATIONFLAGS_OCCLUSION;
        Inputs.occlusionType = IPL_OCCLUSIONTYPE_RAYCAST;
        Inputs.source = Shared.listener;
        Inputs.source.origin = ConvertVector(From);
        Shared.listener.origin = ConvertVector(To);
        iplSimulatorSetSharedInputs(TraceSimulator, IPL_SIMULATIONFLAGS_DIRECT, &Shared);
        iplSourceSetInputs(TraceSource, IPL_SIMULATIONFLAGS_DIRECT, &Inputs);
        iplSimulatorRunDirect(TraceSimulator);
        IPLSimulationOutputs Outputs{};
        iplSourceGetOutputs(TraceSource, IPL_SIMULATIONFLAGS_DIRECT, &Outputs);
        return Outputs.direct.occlusion < 0.5f;
    }

private:
    struct FPart
    {
        TWeakObjectPtr<UPrimitiveComponent> Component;
        /** Where the part was when the current mesh was built. */
        FTransform ToBody;
    };

    struct FBody
    {
        uint32 Id = 0;
        /** What moves the body. Not set for a level, whose geometry is in world space. */
        TWeakObjectPtr<USceneComponent> Root;
        bool bMoves = false;
        FString Name;
        TArray<FPart> Parts;
        FCollisionMeshPtr Mesh;
        FCollisionMeshPtr Building;
        /** When collision last changed and first changed since the last build, or 0. */
        double DirtyTime = 0.0;
        double FirstDirtyTime = 0.0;
        FTransform PlacedTransform;
        bool bPlaced = false;
    };

    UWorld* World;
    TMap<FObjectKey, TUniquePtr<FBody>> Bodies;
    TMap<FObjectKey, FObjectKey> BodyOfComponent;
    /** Components that move relative to what they are attached to, and so need a body of their own. */
    TSet<FObjectKey> Articulated;
    /** Finished and running builds by content, so identical ships share one mesh. */
    TMap<uint64, TWeakPtr<FCollisionMesh, ESPMode::ThreadSafe>> MeshCache;
    TMap<FSoftObjectPath, IPLMaterial> MaterialCache;
    TArray<UE::Tasks::FTask> Builds;
    bool bPlacementChanged = false;
    double NextUpdate = 0.0;
    double NextDraw = 0.0;
    FDelegateHandle CreateHandle;
    FDelegateHandle DestroyHandle;
    FDelegateHandle ShutDownHandle;
    IPLSimulator TraceSimulator = nullptr;
    IPLSource TraceSource = nullptr;

    static inline FSceneCollector* Active = nullptr;
    static inline uint32 NextId = 1;

    // --- Finding collision ---

    void OnPhysicsCreated(UActorComponent* Component)
    {
        if (UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Component); Primitive && Primitive->GetWorld() == World)
        {
            Add(*Primitive);
        }
    }

    void OnPhysicsDestroyed(UActorComponent* Component)
    {
        Remove(Component);
    }

    void OnShutDown()
    {
        UE::Tasks::Wait(Builds);
        Builds.Reset();
        GPlacedMeshes.Reset();
        iplSourceRelease(&TraceSource);
        iplSimulatorRelease(&TraceSimulator);
        MeshCache.Reset();
        for (auto& Pair : Bodies)
        {
            Pair.Value->Mesh.Reset();
            Pair.Value->Building.Reset();
            Pair.Value->bPlaced = false;
            MarkDirty(*Pair.Value);
        }
    }

    static bool BlocksSound(const UPrimitiveComponent& Component)
    {
        // Shape and brush components are triggers and invisible walls. Characters move too much to be worth tracing.
        if (Component.IsA<UShapeComponent>() || Component.IsA<UBrushComponent>() || Component.IsA<USkeletalMeshComponent>() ||
            !CollisionEnabledHasQuery(Component.GetCollisionEnabled()) ||
            Component.GetCollisionResponseToChannel(ECC_Visibility) != ECR_Block ||
            Component.GetCollisionObjectType() == ECC_Pawn)
        {
            return false;
        }
        for (const USceneComponent* Node = &Component; Node; Node = Node->GetAttachParent())
        {
            const AActor* Owner = Node->GetOwner();
            if (!Owner || Owner->IsA<APawn>())
            {
                return false;
            }
            const USteamAudioDynamicObjectComponent* Exported = Owner->FindComponentByClass<USteamAudioDynamicObjectComponent>();
            if (Exported && Exported->Asset.IsAsset())
            {
                return false;
            }
        }
        if (Component.Mobility != EComponentMobility::Movable)
        {
            const ASteamAudioStaticMeshActor* Exported = ASteamAudioStaticMeshActor::FindInLevel(Component.GetWorld(), Component.GetComponentLevel());
            if (Exported && Exported->Asset.IsAsset())
            {
                return false;
            }
        }
        return Component.IsA<UInstancedStaticMeshComponent>() || 2.0 * Component.Bounds.BoxExtent.GetMax() >= MinSizeCm;
    }

    /** The component that carries the given one along, or null if it never moves. */
    USceneComponent* FindRoot(const UPrimitiveComponent& Component) const
    {
        if (Component.Mobility != EComponentMobility::Movable)
        {
            return nullptr;
        }
        USceneComponent* Node = const_cast<UPrimitiveComponent*>(&Component);
        while (Node->GetAttachParent() && !Articulated.Contains(Node))
        {
            Node = Node->GetAttachParent();
        }
        return Node;
    }

    static FTransform WithoutScale(const FTransform& Transform)
    {
        return FTransform(Transform.GetRotation(), Transform.GetLocation());
    }

    static void MarkDirty(FBody& Body)
    {
        Body.DirtyTime = FPlatformTime::Seconds();
        if (Body.FirstDirtyTime == 0.0)
        {
            Body.FirstDirtyTime = Body.DirtyTime;
        }
    }

    void Add(UPrimitiveComponent& Component)
    {
        if (!BlocksSound(Component))
        {
            return;
        }
        Remove(&Component);
        USceneComponent* Root = FindRoot(Component);
        UObject* Key = Root ? static_cast<UObject*>(Root) : Component.GetComponentLevel();
        TUniquePtr<FBody>& Body = Bodies.FindOrAdd(Key);
        if (!Body)
        {
            Body = MakeUnique<FBody>();
            Body->Id = NextId++;
            Body->Root = Root;
            Body->bMoves = Root != nullptr;
            Body->Name = Root ? GetNameSafe(Root->GetOwner()) : GetNameSafe(Key->GetOutermostObject());
        }
        Body->Parts.Add({ &Component, FTransform::Identity });
        BodyOfComponent.Add(&Component, Key);
        MarkDirty(*Body);
    }

    void Remove(const UActorComponent* Component)
    {
        FObjectKey Key;
        if (BodyOfComponent.RemoveAndCopyValue(Component, Key))
        {
            if (const TUniquePtr<FBody>* Body = Bodies.Find(Key))
            {
                (*Body)->Parts.RemoveAllSwap([&](const FPart& Part) { return !Part.Component.IsValid() || Part.Component.Get() == Component; });
                MarkDirty(**Body);
            }
        }
    }

    /** Moves parts to another body if they were reattached or have moved relative to the body they are in. */
    void Regroup()
    {
        TArray<UPrimitiveComponent*> Changed;
        for (auto It = Bodies.CreateIterator(); It; ++It)
        {
            FBody& Body = *It->Value;
            if (Body.Parts.Num() == 0)
            {
                bPlacementChanged |= Body.bPlaced;
                It.RemoveCurrent();
                continue;
            }
            if (!Body.bMoves)
            {
                continue;
            }
            const USceneComponent* Root = Body.Root.Get();
            if (!Root)
            {
                for (const FPart& Part : Body.Parts)
                {
                    if (UPrimitiveComponent* Component = Part.Component.Get())
                    {
                        Changed.Add(Component);
                    }
                }
                continue;
            }
            const FTransform WorldToBody = WithoutScale(Root->GetComponentTransform()).Inverse();
            for (const FPart& Part : Body.Parts)
            {
                UPrimitiveComponent* Component = Part.Component.Get();
                if (!Component)
                {
                    continue;
                }
                if (FindRoot(*Component) != Root)
                {
                    Changed.Add(Component);
                }
                else if (Component != Root && Body.DirtyTime == 0.0)
                {
                    const FTransform ToBody = Component->GetComponentTransform() * WorldToBody;
                    if (!ToBody.GetLocation().Equals(Part.ToBody.GetLocation(), 5.0) || ToBody.GetRotation().AngularDistance(Part.ToBody.GetRotation()) > FMath::DegreesToRadians(3.0))
                    {
                        // The part itself may be bolted to something that moves, such as a hinge.
                        USceneComponent* Mover = Component;
                        const FTransform Movement = Part.ToBody.Inverse() * ToBody;
                        for (USceneComponent* Parent = Mover->GetAttachParent(); Parent && Parent != Root; Parent = Parent->GetAttachParent())
                        {
                            if (Parent->GetOwner() != Component->GetOwner())
                            {
                                break;
                            }
                            if (const FPart* ParentPart = Body.Parts.FindByPredicate([Parent](const FPart& Other) { return Other.Component.Get() == Parent; }))
                            {
                                const FTransform ParentToBody = Parent->GetComponentTransform() * WorldToBody;
                                if (!(ParentPart->ToBody.Inverse() * ParentToBody).Equals(Movement, 0.1))
                                {
                                    break;
                                }
                                Mover = Parent;
                            }
                        }
                        Articulated.Add(Mover);
                        Changed.Add(Component);
                    }
                }
            }
        }
        for (UPrimitiveComponent* Component : Changed)
        {
            Remove(Component);
            Add(*Component);
        }
    }

    // --- Building meshes ---

    /** Looks up an asset in the material mapping, trying the parents of material instances too. */
    static const FPhysMatToSteamAudioMatTable_Value* FindMapping(const UObject* Asset)
    {
        const auto& Table = GetDefault<USteamAudioSettings>()->PhysMatToSteamAudioMatTable;
        while (Asset)
        {
            if (const FPhysMatToSteamAudioMatTable_Value* Value = Table.Find(FSoftObjectPath(Asset)))
            {
                return Value;
            }
            const UMaterialInstance* Instance = Cast<UMaterialInstance>(Asset);
            Asset = Instance ? Instance->Parent : nullptr;
        }
        return nullptr;
    }

    /** Collects the shapes and materials of a body, and a hash of all of it. */
    class FInputBuilder
    {
    public:
        FMeshInput Input;
        FXxHash64Builder Hash;

        explicit FInputBuilder(TMap<FSoftObjectPath, IPLMaterial>& InMaterialCache) : MaterialCache(InMaterialCache) {}

        void AddComponent(const UPrimitiveComponent& Component, const FTransform& WorldToBody)
        {
            BeginComponent(Component);
            if (const ULandscapeHeightfieldCollisionComponent* Landscape = Cast<ULandscapeHeightfieldCollisionComponent>(&Component))
            {
                AddLandscape(*Landscape, WorldToBody);
                return;
            }
            UBodySetup* BodySetup = const_cast<UPrimitiveComponent&>(Component).GetBodySetup();
            if (!BodySetup)
            {
                return;
            }
            if (const UInstancedStaticMeshComponent* Instanced = Cast<UInstancedStaticMeshComponent>(&Component))
            {
                const double MeshSize = Instanced->GetStaticMesh() ? 2.0 * Instanced->GetStaticMesh()->GetBounds().BoxExtent.GetMax() : 0.0;
                for (int32 Index = 0; Index < Instanced->GetInstanceCount(); ++Index)
                {
                    FTransform Transform;
                    if (Instanced->GetInstanceTransform(Index, Transform, true) && MeshSize * Transform.GetScale3D().GetAbsMax() >= MinSizeCm)
                    {
                        AddBodySetup(*BodySetup, Transform * WorldToBody);
                    }
                }
            }
            else
            {
                AddBodySetup(*BodySetup, Component.GetComponentTransform() * WorldToBody);
            }
        }

    private:
        TMap<FSoftObjectPath, IPLMaterial>& MaterialCache;
        TMap<FSoftObjectPath, int32> MaterialIndices;
        const UPrimitiveComponent* Current = nullptr;
        /** Set if the whole component uses one material. */
        TOptional<int32> ComponentMaterial;

        int32 GetMaterial(const FSoftObjectPath& Path)
        {
            if (Path.IsNull())
            {
                return Transparent;
            }
            if (const int32* Index = MaterialIndices.Find(Path))
            {
                return *Index;
            }
            const IPLMaterial* Material = MaterialCache.Find(Path);
            if (!Material)
            {
                Material = &MaterialCache.Add(Path, GetDefault<USteamAudioSettings>()->GetMaterialForAsset(Path));
            }
            Hash.Update(Material, sizeof(IPLMaterial));
            return MaterialIndices.Add(Path, Input.Materials.Add(*Material));
        }

        void BeginComponent(const UPrimitiveComponent& Component)
        {
            Current = &Component;
            ComponentMaterial.Reset();
            for (const AActor* Actor = Component.GetOwner(); Actor; Actor = Actor->GetAttachParentActor())
            {
                const USteamAudioGeometryComponent* Geometry = Actor->FindComponentByClass<USteamAudioGeometryComponent>();
                if (Geometry && Geometry->Material.IsValid())
                {
                    ComponentMaterial = GetMaterial(Geometry->Material);
                    return;
                }
            }
            const UStaticMeshComponent* MeshComponent = Cast<UStaticMeshComponent>(&Component);
            if (const FPhysMatToSteamAudioMatTable_Value* Value = MeshComponent ? FindMapping(MeshComponent->GetStaticMesh()) : nullptr)
            {
                ComponentMaterial = GetMaterial(Value->SteamAudioMaterial);
            }
        }

        const FSoftObjectPath& GetDefaultMaterial() const { return GetDefault<USteamAudioSettings>()->DefaultMeshMaterial; }

        /** Simple collision has no sections, so use the first render material that is mapped. */
        int32 GetSimpleMaterial()
        {
            if (ComponentMaterial.IsSet())
            {
                return *ComponentMaterial;
            }
            const FBodyInstance* Body = Current->GetBodyInstance();
            const FPhysMatToSteamAudioMatTable_Value* Value = Body ? FindMapping(Body->GetSimplePhysicalMaterial()) : nullptr;
            for (int32 Slot = 0; !Value && Slot < Current->GetNumMaterials(); ++Slot)
            {
                Value = FindMapping(Current->GetMaterial(Slot));
            }
            return GetMaterial(Value ? Value->SteamAudioMaterial : GetDefaultMaterial());
        }

        int32 GetSectionMaterial(int32 Slot)
        {
            if (ComponentMaterial.IsSet())
            {
                return *ComponentMaterial;
            }
            const UMaterialInterface* Material = Current->GetMaterial(Slot);
            const FPhysMatToSteamAudioMatTable_Value* Value = FindMapping(Material);
            if (!Value && Material)
            {
                Value = FindMapping(Material->GetPhysicalMaterial());
            }
            return GetMaterial(Value ? Value->SteamAudioMaterial : GetDefaultMaterial());
        }

        /** Hashes to a tenth of a millimetre, so that ships at different places in the world give the same result. */
        void HashTransform(const FTransform& Transform)
        {
            const FMatrix Matrix = Transform.ToMatrixWithScale();
            for (int32 Row = 0; Row < 4; ++Row)
            {
                for (int32 Column = 0; Column < 3; ++Column)
                {
                    const int64 Value = FMath::RoundToInt64(Matrix.M[Row][Column] * (Row == 3 ? 10.0 : 1000.0));
                    Hash.Update(&Value, sizeof(Value));
                }
            }
        }

        FCollisionShape& AddShape(const FTransform& ShapeToComponent, const FTransform& ComponentToBody)
        {
            FCollisionShape& Shape = Input.Shapes.AddDefaulted_GetRef();
            Shape.ShapeToComponent = ShapeToComponent;
            Shape.ComponentToBody = ComponentToBody;
            return Shape;
        }

        void AddBodySetup(const UBodySetup& BodySetup, const FTransform& ComponentToBody)
        {
            const void* Source = &BodySetup;
            Hash.Update(&Source, sizeof(Source));
            HashTransform(ComponentToBody);

            if (BodySetup.GetCollisionTraceFlag() == CTF_UseComplexAsSimple)
            {
                TArray<int32, TInlineAllocator<4>> Materials;
                for (int32 Slot = 0; Slot < FMath::Max(Current->GetNumMaterials(), 1); ++Slot)
                {
                    Materials.Add(GetSectionMaterial(Slot));
                }
                Hash.Update(Materials.GetData(), Materials.Num() * sizeof(int32));
                for (const Chaos::FTriangleMeshImplicitObjectPtr& TriangleMesh : BodySetup.TriMeshGeometries)
                {
                    if (TriangleMesh)
                    {
                        FCollisionShape& Shape = AddShape(FTransform::Identity, ComponentToBody);
                        Shape.TriangleMesh = TriangleMesh;
                        Shape.Materials = Materials;
                    }
                }
                return;
            }

            // Anything without simple collision can be walked through, such as grass and ropes, and doesn't block sound.
            const FKAggregateGeom& Geometry = BodySetup.AggGeom;
            if (Geometry.GetElementCount() == 0)
            {
                return;
            }
            const int32 Material = GetSimpleMaterial();
            Hash.Update(&Material, sizeof(Material));
            for (const FKConvexElem& Convex : Geometry.ConvexElems)
            {
                if (Convex.GetChaosConvexMesh())
                {
                    FCollisionShape& Shape = AddShape(Convex.GetTransform(), ComponentToBody);
                    Shape.Convex = Convex.GetChaosConvexMesh();
                    Shape.Materials = { Material };
                }
            }
            for (const FKBoxElem& Box : Geometry.BoxElems)
            {
                FCollisionShape& Shape = AddShape(Box.GetTransform(), ComponentToBody);
                Shape.HalfExtents = 0.5 * FVector(Box.X, Box.Y, Box.Z);
                Shape.Materials = { Material };
            }
            for (const FKSphereElem& Sphere : Geometry.SphereElems)
            {
                FCollisionShape& Shape = AddShape(Sphere.GetTransform(), ComponentToBody);
                Shape.HalfExtents = FVector(Sphere.Radius);
                Shape.bRound = true;
                Shape.Materials = { Material };
            }
            for (const FKSphylElem& Capsule : Geometry.SphylElems)
            {
                FCollisionShape& Shape = AddShape(Capsule.GetTransform(), ComponentToBody);
                Shape.HalfExtents = FVector(Capsule.Radius, Capsule.Radius, 0.5 * Capsule.Length + Capsule.Radius);
                Shape.bRound = true;
                Shape.Materials = { Material };
            }
        }

        void AddLandscape(const ULandscapeHeightfieldCollisionComponent& Landscape, const FTransform& WorldToBody)
        {
            if (!Landscape.HeightfieldRef || !Landscape.HeightfieldRef->HeightfieldGeometry)
            {
                return;
            }
            const ALandscapeProxy* Proxy = Landscape.GetLandscapeProxy();
            const FPhysMatToSteamAudioMatTable_Value* Value = Proxy ? FindMapping(Proxy->GetLandscapeMaterial()) : nullptr;
            // The scale is part of the height field itself.
            FCollisionShape& Shape = AddShape(FTransform::Identity, WithoutScale(Landscape.GetComponentTransform()) * WorldToBody);
            Shape.HeightField = Landscape.HeightfieldRef->HeightfieldGeometry;
            Shape.Materials = { ComponentMaterial.IsSet() ? *ComponentMaterial : GetMaterial(Value ? Value->SteamAudioMaterial : GetDefault<USteamAudioSettings>()->DefaultLandscapeMaterial) };
            const void* Source = Shape.HeightField.GetReference();
            Hash.Update(&Source, sizeof(Source));
            HashTransform(Shape.ComponentToBody);
            Hash.Update(Shape.Materials.GetData(), sizeof(int32));
        }
    };

    void StartBuilds(FSteamAudioManager& Manager, double Now)
    {
        Builds.RemoveAllSwap([](const UE::Tasks::FTask& Task) { return Task.IsCompleted(); });
        for (auto& Pair : Bodies)
        {
            FBody& Body = *Pair.Value;
            if (Body.DirtyTime == 0.0 || (Now - Body.DirtyTime < SettleSeconds && Now - Body.FirstDirtyTime < MaxSettleSeconds))
            {
                continue;
            }
            TRACE_CPUPROFILER_EVENT_SCOPE(SteamAudio_CollectCollision);
            Body.DirtyTime = Body.FirstDirtyTime = 0.0;

            const FTransform WorldToBody = Body.Root.IsValid() ? WithoutScale(Body.Root->GetComponentTransform()).Inverse() : FTransform::Identity;
            FInputBuilder Builder(MaterialCache);
            for (FPart& Part : Body.Parts)
            {
                if (const UPrimitiveComponent* Component = Part.Component.Get())
                {
                    Part.ToBody = Component->GetComponentTransform() * WorldToBody;
                    Builder.AddComponent(*Component, WorldToBody);
                }
            }

            TWeakPtr<FCollisionMesh, ESPMode::ThreadSafe>& Cached = MeshCache.FindOrAdd(Builder.Hash.Finalize().Hash);
            Body.Building = Cached.Pin();
            if (!Body.Building)
            {
                Body.Building = MakeShared<FCollisionMesh, ESPMode::ThreadSafe>();
                if (!Manager.CreateEmptyScene(Body.Building->SubScene))
                {
                    Body.Building.Reset();
                    continue;
                }
                Cached = Body.Building;
                Builds.Add(UE::Tasks::Launch(TEXT("SteamAudio_BuildCollisionMesh"), [Input = MoveTemp(Builder.Input), Mesh = Body.Building, Name = Body.Name, NumParts = Body.Parts.Num()]()
                {
                    FMeshBuilder::Build(Input, *Mesh);
                    UE_LOG(LogSteamAudio, Log, TEXT("Built collision mesh for %s: %d components, %d triangles, %.1f ms on a worker thread."), *Name, NumParts, Mesh->NumTriangles, Mesh->BuildMs);
                }, LowLevelTasks::ETaskPriority::BackgroundNormal));
            }
        }
    }

    // --- Updating the scene ---

    static IPLMatrix4x4 ToMatrix(const FTransform& Transform)
    {
        const IPLVector3 Columns[4] = {
            ConvertVector(Transform.TransformVectorNoScale(ConvertVectorInverse({ 1, 0, 0 }, false)), false),
            ConvertVector(Transform.TransformVectorNoScale(ConvertVectorInverse({ 0, 1, 0 }, false)), false),
            ConvertVector(Transform.TransformVectorNoScale(ConvertVectorInverse({ 0, 0, 1 }, false)), false),
            ConvertVector(Transform.GetLocation()) };
        IPLMatrix4x4 Matrix{};
        for (int32 Column = 0; Column < 4; ++Column)
        {
            Matrix.elements[0][Column] = Columns[Column].x;
            Matrix.elements[1][Column] = Columns[Column].y;
            Matrix.elements[2][Column] = Columns[Column].z;
        }
        Matrix.elements[3][3] = 1.0f;
        return Matrix;
    }

    static FTransform GetTransform(const FBody& Body)
    {
        return Body.Root.IsValid() ? WithoutScale(Body.Root->GetComponentTransform()) : FTransform::Identity;
    }

    void PlaceMeshes(FSteamAudioManager& Manager)
    {
        for (auto& Pair : Bodies)
        {
            FBody& Body = *Pair.Value;
            if (Body.Building && Body.Building->bReady)
            {
                bPlacementChanged |= Body.Building != Body.Mesh || !Body.bPlaced;
                Body.Mesh = MoveTemp(Body.Building);
                Body.Building.Reset();
            }
            if (Body.bPlaced)
            {
                const FTransform Transform = GetTransform(Body);
                bPlacementChanged |= !Transform.GetLocation().Equals(Body.PlacedTransform.GetLocation(), 2.0) ||
                    Transform.GetRotation().AngularDistance(Body.PlacedTransform.GetRotation()) > FMath::DegreesToRadians(0.2);
            }
        }
        if (!bPlacementChanged)
        {
            return;
        }
        bPlacementChanged = false;

        TArray<FPlacedMesh> Placed;
        for (auto& Pair : Bodies)
        {
            FBody& Body = *Pair.Value;
            if (Body.Mesh)
            {
                Body.bPlaced = true;
                Body.PlacedTransform = GetTransform(Body);
                if (Body.Mesh->NumTriangles > 0)
                {
                    Placed.Add({ Body.Id, Body.Mesh, ToMatrix(Body.PlacedTransform) });
                }
            }
        }
        Manager.QueueSceneUpdate([Placed = MoveTemp(Placed), &Manager](IPLScene& Scene) { GPlacedMeshes.Apply(Placed, Scene, Manager); });
    }

#if ENABLE_DRAW_DEBUG
    void DrawGeometry(FSteamAudioManager& Manager, double Now)
    {
        if (!CVarDrawGeometry.GetValueOnGameThread() || Now < NextDraw)
        {
            return;
        }
        constexpr float Interval = 0.1f;
        constexpr double RangeSquared = FMath::Square(3000.0);
        NextDraw = Now + Interval;
        const FVector Listener = ConvertVectorInverse(Manager.GetListenerCoordinates().origin);
        TArray<FBatchedLine> Lines;
        for (const auto& Pair : Bodies)
        {
            const FBody& Body = *Pair.Value;
            if (!Body.bPlaced || !Body.Mesh)
            {
                continue;
            }
            const FVector3f LocalListener(Body.PlacedTransform.InverseTransformPosition(Listener));
            const FLinearColor Color = Body.Root.IsValid() ? FLinearColor(1.0f, 0.4f, 0.0f) : FLinearColor(0.0f, 1.0f, 0.3f);
            for (const FIntVector& Triangle : Body.Mesh->Triangles)
            {
                const FVector3f Corners[3] = { Body.Mesh->Vertices[Triangle.X], Body.Mesh->Vertices[Triangle.Y], Body.Mesh->Vertices[Triangle.Z] };
                if (FVector3f::DistSquared((Corners[0] + Corners[1] + Corners[2]) / 3.0f, LocalListener) < RangeSquared)
                {
                    for (int32 Edge = 0; Edge < 3; ++Edge)
                    {
                        Lines.Emplace(Body.PlacedTransform.TransformPosition(FVector(Corners[Edge])), Body.PlacedTransform.TransformPosition(FVector(Corners[(Edge + 1) % 3])), Color, 1.5f * Interval, 0.0f, SDPG_World);
                    }
                }
            }
        }
        if (ULineBatchComponent* Batcher = World->GetLineBatcher(UWorld::ELineBatcherType::World))
        {
            Batcher->DrawLines(Lines);
        }
    }
#endif
};

}

// ---------------------------------------------------------------------------------------------------------------------
// USteamAudioSceneSubsystem
// ---------------------------------------------------------------------------------------------------------------------

USteamAudioSceneSubsystem::USteamAudioSceneSubsystem() = default;
USteamAudioSceneSubsystem::~USteamAudioSceneSubsystem() = default;

bool USteamAudioSceneSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
    return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void USteamAudioSceneSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
    Super::OnWorldBeginPlay(InWorld);
    if (InWorld.GetNetMode() != NM_DedicatedServer)
    {
        Collector = MakeUnique<SteamAudio::FSceneCollector>(InWorld);
    }
}

void USteamAudioSceneSubsystem::Deinitialize()
{
    Collector.Reset();
    Super::Deinitialize();
}

void USteamAudioSceneSubsystem::Tick(float DeltaTime)
{
    Super::Tick(DeltaTime);
    if (Collector)
    {
        QUICK_SCOPE_CYCLE_COUNTER(STAT_SteamAudioScene);
        CSV_SCOPED_TIMING_STAT(SteamAudio, CollectScene);
        Collector->Tick();
    }
}

TStatId USteamAudioSceneSubsystem::GetStatId() const
{
    RETURN_QUICK_DECLARE_CYCLE_STAT(USteamAudioSceneSubsystem, STATGROUP_Tickables);
}

bool USteamAudioSceneSubsystem::IsSceneUpToDate() const
{
    return Collector && Collector->IsUpToDate();
}

int32 USteamAudioSceneSubsystem::GetNumTriangles() const
{
    int32 Meshes = 0;
    int32 Triangles = 0;
    if (Collector)
    {
        Collector->GetStats(Meshes, Triangles);
    }
    return Triangles;
}

int32 USteamAudioSceneSubsystem::GetNumMeshes() const
{
    int32 Meshes = 0;
    int32 Triangles = 0;
    if (Collector)
    {
        Collector->GetStats(Meshes, Triangles);
    }
    return Meshes;
}

bool USteamAudioSceneSubsystem::IsSoundBlocked(const FVector& From, const FVector& To) const
{
    return Collector && Collector->IsBlocked(From, To);
}
