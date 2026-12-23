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

#include "SteamAudioOcclusionTracer.h"
#include "SteamAudioManager.h"
#include "SteamAudioQuality.h"

namespace SteamAudio {

/** Impact sounds start on a surface, so begin tracing this far in front of it, in metres. */
static constexpr float SurfaceOffset = 0.2f;

/** Sounds attached to an object often start inside its collision. If all directions are blocked within this distance,
    that is what happened, and tracing begins where the collision ends, up to MaxEscape further on. */
static constexpr float EnclosedDistance = 0.75f;
static constexpr float EscapeStep = 0.25f;
static constexpr float MaxEscape = 1.5f;

/** Size of a source. Makes sound fade over this distance when passing behind an edge. */
static constexpr float SourceRadius = 1.0f;

/** One surface from each end. Steam Audio averages them, so this gives the loss of a single wall. Tracing more would
    count one wall several times, because collision is often made of overlapping pieces. */
static constexpr int TransmissionSurfaces = 2;

static IPLVector3 Offset(const IPLVector3& Point, const IPLVector3& Direction, float Distance)
{
    return { Point.x + Direction.x * Distance, Point.y + Direction.y * Distance, Point.z + Direction.z * Distance };
}

void FOcclusionTracer::Release()
{
    iplSourceRelease(&Source);
    iplSimulatorRelease(&Simulator);
}

bool FOcclusionTracer::Begin(FSteamAudioManager& Manager)
{
    if (!Manager.IsInitialized() || !Manager.GetScene())
    {
        return false;
    }
    if (!Simulator)
    {
        IPLSimulationSettings Settings = Manager.GetRealTimeSettings(IPL_SIMULATIONFLAGS_DIRECT);
        Settings.maxNumSources = 1;
        Settings.numThreads = 1;
        IPLSourceSettings SourceSettings{ IPL_SIMULATIONFLAGS_DIRECT };
        if (iplSimulatorCreate(Manager.GetContext(), &Settings, &Simulator) != IPL_STATUS_SUCCESS ||
            iplSourceCreate(Simulator, &SourceSettings, &Source) != IPL_STATUS_SUCCESS)
        {
            Release();
            return false;
        }
        iplSourceAdd(Source, Simulator);
    }
    iplSimulatorSetScene(Simulator, Manager.GetScene());
    iplSimulatorCommit(Simulator);
    return true;
}

IPLDirectEffectParams FOcclusionTracer::Run(IPLSimulationInputs& Inputs, const IPLVector3& From, const IPLVector3& To)
{
    IPLSimulationSharedInputs Shared{};
    Shared.listener.ahead = { 0, 0, -1 };
    Shared.listener.up = { 0, 1, 0 };
    Shared.listener.right = { 1, 0, 0 };
    Inputs.flags = IPL_SIMULATIONFLAGS_DIRECT;
    Inputs.source = Shared.listener;
    Inputs.source.origin = From;
    Shared.listener.origin = To;

    iplSimulatorSetSharedInputs(Simulator, IPL_SIMULATIONFLAGS_DIRECT, &Shared);
    iplSourceSetInputs(Source, IPL_SIMULATIONFLAGS_DIRECT, &Inputs);
    iplSimulatorRunDirect(Simulator);
    IPLSimulationOutputs Outputs{};
    iplSourceGetOutputs(Source, IPL_SIMULATIONFLAGS_DIRECT, &Outputs);
    return Outputs.direct;
}

bool FOcclusionTracer::IsBlocked(const IPLVector3& From, const IPLVector3& To)
{
    IPLSimulationInputs Inputs{};
    Inputs.directFlags = IPL_DIRECTSIMULATIONFLAGS_OCCLUSION;
    Inputs.occlusionType = IPL_OCCLUSIONTYPE_RAYCAST;
    return Run(Inputs, From, To).occlusion < 0.5f;
}

bool FOcclusionTracer::IsBlocked(FSteamAudioManager& Manager, const IPLVector3& From, const IPLVector3& To)
{
    return Begin(Manager) && IsBlocked(From, To);
}

bool FOcclusionTracer::IsEnclosed(const IPLVector3& Point)
{
    static constexpr IPLVector3 Directions[] = { { 0, 1, 0 }, { 1, 0, 0 }, { -1, 0, 0 }, { 0, 0, 1 }, { 0, 0, -1 }, { 0, -1, 0 } };
    for (const IPLVector3& Direction : Directions)
    {
        if (!IsBlocked(Point, Offset(Point, Direction, EnclosedDistance)))
        {
            return false;
        }
    }
    return true;
}

FOcclusionResult FOcclusionTracer::Trace(FSteamAudioManager& Manager, const IPLVector3& SourcePosition, const IPLVector3& Listener)
{
    FOcclusionResult Result;
    const IPLVector3 ToListener{ Listener.x - SourcePosition.x, Listener.y - SourcePosition.y, Listener.z - SourcePosition.z };
    const float Distance = FMath::Sqrt(ToListener.x * ToListener.x + ToListener.y * ToListener.y + ToListener.z * ToListener.z);
    if (Distance < 2.0f * SurfaceOffset || !Begin(Manager))
    {
        return Result;
    }
    const IPLVector3 Direction{ ToListener.x / Distance, ToListener.y / Distance, ToListener.z / Distance };

    const IPLVector3 Front = Offset(SourcePosition, Direction, SurfaceOffset);
    IPLVector3 Start = Front;
    if (IsBlocked(Front, Listener) && IsEnclosed(Front))
    {
        for (float Escape = EscapeStep; Escape <= MaxEscape && SurfaceOffset + Escape < Distance; Escape += EscapeStep)
        {
            // Outside once there is a surface behind the point, and it isn't inside the next piece of collision.
            const IPLVector3 Point = Offset(SourcePosition, Direction, SurfaceOffset + Escape);
            if (IsBlocked(Point, Front) && !IsEnclosed(Point))
            {
                Start = Point;
                break;
            }
        }
    }

    IPLSimulationInputs Inputs{};
    Inputs.directFlags = static_cast<IPLDirectSimulationFlags>(IPL_DIRECTSIMULATIONFLAGS_OCCLUSION | IPL_DIRECTSIMULATIONFLAGS_TRANSMISSION);
    Inputs.occlusionType = IPL_OCCLUSIONTYPE_VOLUMETRIC;
    Inputs.occlusionRadius = SourceRadius;
    Inputs.numOcclusionSamples = FQuality::Get(FQuality::GetLevel(), Manager.GetSteamAudioSettings()).OcclusionSamples;
    Inputs.numTransmissionRays = TransmissionSurfaces;
    const IPLDirectEffectParams Direct = Run(Inputs, Start, Listener);
    Result.Visible = Direct.occlusion;
    for (int Band = 0; Band < 3; ++Band)
    {
        Result.Transmission[Band] = Direct.transmission[Band];
    }
    return Result;
}

}
