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

#pragma once

#include "SteamAudioModule.h"
#include "Tickable.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "Misc/QueuedThreadPool.h"
#include "SteamAudioCommon.h"
#include "SteamAudioSettings.h"
#include "SteamAudioVoiceReflections.h"

class USteamAudioDynamicObjectComponent;
class USteamAudioListenerComponent;
class USteamAudioSourceComponent;
class AStaticMeshActor;

namespace SteamAudio {

// ---------------------------------------------------------------------------------------------------------------------
// FSteamAudioPluginListener
// ---------------------------------------------------------------------------------------------------------------------

/**
 * Receives callbacks from Unreal's built-in audio engine.
 */
class FSteamAudioPluginListener : public IAudioPluginListener
{
public:
    /**
     * Inherited from IAudioPluginListener
     */

    /** Called to specify the latest listener position and orientation. */
    virtual void OnListenerUpdated(FAudioDevice* AudioDevice, const int32 ViewportIndex, const FTransform& ListenerTransform, const float InDeltaSeconds) override;

    IPLCoordinateSpace3 GetListenerCoordinates() { return ListenerCoordinates; }

private:
    /** The current listener position and orientation. */
    IPLCoordinateSpace3 ListenerCoordinates;
};


// ---------------------------------------------------------------------------------------------------------------------
// FSteamAudioManager
// ---------------------------------------------------------------------------------------------------------------------

class FSimulationThreadRunnable;

enum class EManagerInitReason : uint8
{
    NONE,
    EXPORTING_SCENE,
    GENERATING_PROBES,
    BAKING,
    PLAYING,
};

/**
 * Singleton class that contains global Steam Audio state.
 */
class STEAMAUDIO_API FSteamAudioManager : public FTickableGameObject
{
public:
    FSteamAudioManager();

    ~FSteamAudioManager();

    /**
     * Inherited from FTickableObjectBase
     */

    /** Called once every frame. */
    virtual void Tick(float DeltaTime) override;

    /** Returns the stat id to use for this object. */
    virtual TStatId GetStatId() const override;

    IPLContext GetContext() { return Context; }
    IPLHRTF GetHRTF() { return HRTF; }
    IPLScene GetScene() { return Scene; }
    IPLSimulator GetSimulator() { return Simulator; }
    IPLCoordinateSpace3 GetListenerCoordinates();
    FSteamAudioSettings GetSteamAudioSettings() const { return SteamAudioSettings; }
    bool IsInitialized() const { return bInitializationSucceded; }

    /** Hold for reading while tracing rays, and for writing while changing the scene. */
    FRWLock& GetSceneLock() { return SceneLock; }

    /** Changes the scene on the simulation thread as soon as that is idle, then commits it. The function may replace the
        scene. An update that hasn't started yet is dropped, so each one has to be complete. Game thread only. */
    void QueueSceneUpdate(TUniqueFunction<void(IPLScene&)> Update);

    /** True until the last queued update has been committed. Game thread only. */
    bool IsSceneUpdatePending() const { return bSceneChanged || bUpdatingScene; }

    /** Call after changing the scene directly, so that it gets committed. */
    void MarkSceneChanged() { bSceneChanged = true; }

    /** Counts exported geometry, which is added to the scene directly and so ties us to that scene. */
    void AddExportedGeometry(int Delta) { NumExportedGeometry += Delta; bSceneChanged = true; }
    bool HasExportedGeometry() const { return NumExportedGeometry > 0; }

    /** Called when shutting down, while the scene still exists and nothing is using it. */
    FSimpleMulticastDelegate OnShutDown;

    /** Creates empty IPLScene based on active scene settings. */
    bool CreateEmptyScene(IPLScene& SubScene);

    /** Updates the iplStaticMesh data. */
    void UpdateStaticMesh();

    /** Updates the iplStaticMesh material data on specified StaticMeshActor. */
    void UpdateStaticMeshMaterial(AStaticMeshActor* StaticMeshActor);

    /** Initializes the HRTF. */
    bool InitHRTF(IPLAudioSettings& AudioSettings);

    /** Initializes the global Steam Audio state. */
    bool InitializeSteamAudio(EManagerInitReason Reason);

    /** Makes sure Steam Audio is initialized for playback. Called on the audio render thread whenever a source starts,
        so it only blocks on the game thread if initialization hasn't happened yet. */
    void EnsureInitializedForAudioThread();

    /** Sets the Steam Audio enabled mode. */
    void SetSteamAudioEnabled(bool bNewIsSteamAudioEnabled);

    /** Returns the Steam Audio enabled mode. */
    bool IsSteamAudioEnabled() { return bIsSteamAudioEnabled; }

    /** Shuts down the global Steam Audio state. */
    void ShutDownSteamAudio(bool bResetFlags = true);

    /** Initializes the audio plugin listener. */
    void RegisterAudioPluginListener(FAudioDevice* OwningDevice);

    /** Returns the Steam Audio simulation settings to use at runtime. */
    IPLSimulationSettings GetRealTimeSettings(IPLSimulationFlags Flags);

    /** Returns the Steam Audio simulation settings to use while baking. */
    IPLSimulationSettings GetBakingSettings(IPLSimulationFlags Flags);

    /** Creates an Instanced Mesh object for use by the given Steam Audio Dynamic Object component. If needed, loads
        the geometry and material data into a Scene object before instantiation. If another component has already
        loaded this data, we just reference it. */
    IPLInstancedMesh LoadDynamicObject(USteamAudioDynamicObjectComponent* DynamicObjectComponent);

    /** Releases the reference to the geometry and material data for the given Steam Audio Dynamic Mesh component.
        If the reference count reaches zero, the data is destroyed. */
    void UnloadDynamicObject(USteamAudioDynamicObjectComponent* DynamicObjectComponent);

    /** Registers a Steam Audio Source component for simulation. */
    void AddSource(USteamAudioSourceComponent* Source);

    /** Unregisters a Steam Audio Source component from simulation. */
    void RemoveSource(USteamAudioSourceComponent* Source);

    /** True if any Steam Audio Source components are registered. Safe to call on any thread. */
    bool HasSources() const { return NumSources > 0; }

    /** Reflections of single voices. */
    FVoiceReflections& GetVoiceReflections() { return VoiceReflections; }

    /** True if any Steam Audio Listener components are registered. */
    bool HasListeners() const { return Listeners.Num() > 0; }

    /** Registers a Steam Audio Listener component for simulation. */
    void AddListener(USteamAudioListenerComponent* Listener);

    /** Unregisters a Steam Audio Listener component from simulation. */
    void RemoveListener(USteamAudioListenerComponent* Listener);

private:
    /** a cached value indicating whether OpenCL should be initialized */
    bool bShouldInitOpenCL = false;

    /** If equal false, then Steam Audio plugins do not affect the sound */
    bool bIsSteamAudioEnabled = true;

    /** The scene type we were actually able to initialize. */
    IPLSceneType ActualSceneType;

    /** The reflection effect type we were actually able to initialize. */
    IPLReflectionEffectType ActualReflectionEffectType;

    /** The Steam Audio Context object. */
    IPLContext Context;

    /** The (default) HRTF. */
    IPLHRTF HRTF;

    /** The Embree device. */
    IPLEmbreeDevice EmbreeDevice;

    /** The OpenCL device. */
    IPLOpenCLDevice OpenCLDevice;

    /** The Radeon Rays device. */
    IPLRadeonRaysDevice RadeonRaysDevice;

    /** The TrueAudio Next device. */
    IPLTrueAudioNextDevice TrueAudioNextDevice;

    /** The global scene used for simulation. */
    IPLScene Scene;

    /** The Steam Audio Simulator object. */
    IPLSimulator Simulator;

    /** The quality level that Simulator was created for. */
    int32 SimulatorQuality;

    /** Creates a simulator for a quality level. */
    IPLSimulator CreateSimulator(int32 QualityLevel);

    /** Replaces the simulator with one for another quality level. It has to be idle. */
    void ChangeSimulatorQuality(int32 QualityLevel);

    /** True if we've attempted to initialize Steam Audio. */
    bool bInitializationAttempted;

    /** True if we successfully initialized Steam Audio. */
    std::atomic<bool> bInitializationSucceded;

    /** A copy of the Steam Audio settings. */
    FSteamAudioSettings SteamAudioSettings;

    /** True if we've loaded the Steam Audio settings. */
    bool bSettingsLoaded;

    /** Scenes referenced by each dynamic object that's currently loaded. */
    TMap<FString, IPLScene> DynamicObjects;

    /** Reference counts for the scenes referenced by dynamic objects. */
    TMap<FString, int> DynamicObjectRefCounts;

    /** Steam Audio Source components that are currently registered for simulation. */
    TSet<USteamAudioSourceComponent*> Sources;

    /** Size of Sources, for other threads. */
    std::atomic<int> NumSources = 0;

    /** Steam Audio Listener components that are currently registered for simulation. */
    TSet<USteamAudioListenerComponent*> Listeners;

    FVoiceReflections VoiceReflections;

    /** The audio plugin listener used to receive global data from the built-in audio engine. */
    TAudioPluginListenerPtr AudioPluginListener;

    /** Time elapsed since the last time the simulation thread was run. */
    float SimulationUpdateTimeElapsed;

    /** Thread pool containing the simulation thread. */
    FQueuedThreadPool* ThreadPool;

    /** If true, the simulation thread is idle. */
    std::atomic<bool> ThreadPoolIdle;

    /** Guards the scene. Rays are traced on the game, audio and simulation threads. */
    FRWLock SceneLock;

    /** The next change to make to the scene. */
    TUniqueFunction<void(IPLScene&)> PendingSceneUpdate;

    /** True if the scene has changes that haven't been committed. Committing takes milliseconds even without any. */
    std::atomic<bool> bSceneChanged = false;

    /** True while the simulation thread is changing or committing the scene. */
    std::atomic<bool> bUpdatingScene = false;

    /** Number of exported meshes in the scene. */
    std::atomic<int> NumExportedGeometry = 0;

    /** Called by Steam Audio, writes Steam Audio log messages to the Unreal log. */
    static void IPLCALL LogCallback(IPLLogLevel Level, IPLstring Message);

    /** Called by Steam Audio, allocates memory using Unreal's allocator. */
    static void* IPLCALL AllocateCallback(IPLsize Size, IPLsize Alignment);

    /** Called by Steam Audio, frees memory allocated using Unreal's allocator. */
    static void IPLCALL FreeCallback(void* Ptr);
};

}
