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

namespace SteamAudio {

class FSteamAudioManager;

/** How much sound gets from a source to the listener. */
struct FOcclusionResult
{
    /** Fraction of the source that the listener can see: 1 is unobstructed. */
    float Visible = 1.0f;

    /** What passes through the obstacles, for low, middle and high frequencies. */
    float Transmission[3] = { 1.0f, 1.0f, 1.0f };
};

/**
 * Traces occlusion for one voice, without needing a component on an actor. Each voice has its own, so voices can be
 * traced in parallel. All functions need the scene lock to be held for reading.
 */
class FOcclusionTracer
{
public:
    ~FOcclusionTracer() { Release(); }

    /** Lets go of the simulator, and with that of the scene it last used. */
    void Release();

    /** Positions are in Steam Audio's coordinates. */
    FOcclusionResult Trace(FSteamAudioManager& Manager, const IPLVector3& Source, const IPLVector3& Listener);

    /** Traces a single ray. */
    bool IsBlocked(FSteamAudioManager& Manager, const IPLVector3& From, const IPLVector3& To);

private:
    IPLSimulator Simulator = nullptr;
    IPLSource Source = nullptr;

    bool Begin(FSteamAudioManager& Manager);
    bool IsBlocked(const IPLVector3& From, const IPLVector3& To);
    bool IsEnclosed(const IPLVector3& Point);
    IPLDirectEffectParams Run(IPLSimulationInputs& Inputs, const IPLVector3& From, const IPLVector3& To);
};

}
