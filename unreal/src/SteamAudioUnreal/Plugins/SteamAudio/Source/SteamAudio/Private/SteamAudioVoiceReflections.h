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

struct FWaveInstance;

namespace SteamAudio {

/**
 * Reflections of single sounds, from where the sound really is. All other sounds share the reverb at the listener.
 *
 * Simulation takes a moment to follow, so this is for looping and long sounds. The loudest ones each get a slot: a source in
 * the simulator, whose response the reverb submix applies to the sound. The submix does it, and not the voice, so that the
 * reflections still ring out after the sound has stopped.
 */
class FVoiceReflections
{
public:
    static constexpr int32 MaxSlots = 24;

    /** What a slot plays in one block. */
    struct FBlock
    {
        /** Retained: release it. */
        IPLSource Source = nullptr;

        /** False if the sound has stopped or paused. */
        bool bHasInput = false;
    };

    /** Audio thread: describes what a voice is playing. LevelDb decides who gets a slot, Gain is applied to the voice.
        Returns true if the voice has reflections of its own, so it shouldn't be sent to the shared reverb. */
    bool UpdateVoice(uint32 VoiceId, const FWaveInstance& WaveInstance, float LevelDb, float Gain);

    /** The voice has stopped. */
    void ReleaseVoice(uint32 VoiceId);

    /** Audio render thread: passes on what a voice plays, before occlusion. */
    void Write(uint32 VoiceId, const float* Interleaved, int32 NumFrames, int32 NumChannels);

    /** Audio render thread, after all voices: takes the input of a slot. Returns false if the slot is silent. */
    bool Read(int32 Slot, IPLAudioBuffer& Mono, FBlock& OutBlock);

    /** Audio render thread: the slot has finished ringing out, so another sound can have it. */
    void Finish(int32 Slot);

    /** Game thread, while the simulator is idle: gives slots to voices, and tells the simulator where they are. */
    void PrepareSimulation(IPLSimulator Simulator, const IPLSimulationInputs& Defaults, int32 MaxSounds);

    /** Simulation thread: creates a source for another slot if it is needed. This allocates a whole response, which takes
        milliseconds. The next call to PrepareSimulation uses it. */
    void CreateSource(IPLSimulator Simulator);

    /** Game thread, while both simulators are idle. */
    void MoveToSimulator(IPLSimulator From, IPLSimulator To);

    /** Game thread, while the simulator is idle. */
    void ShutDown(IPLSimulator Simulator);

private:
    struct FVoice
    {
        FVector Position = FVector::ZeroVector;
        float LevelDb = 0.0f;
        float Gain = 0.0f;
        int32 Slot = INDEX_NONE;
    };

    struct FSlot
    {
        IPLSource Source = nullptr;
        int32 VoiceId = INDEX_NONE;

        /** The simulation has started, and has finished, for this voice. */
        bool bSimulated = false;
        bool bReady = false;

        /** Has played something that may still ring. */
        bool bRinging = false;
        bool bHasInput = false;
        float LastGain = 0.0f;
        TArray<float> Input;
    };

    void ClearSlot(int32 Slot);

    FCriticalSection Lock;
    TMap<uint32, FVoice> Voices;
    FSlot Slots[MaxSlots];

    /** Number of slots that have a source. */
    int32 NumSources = 0;

    /** Only the simulation thread uses these while it runs, and only the game thread while it is idle. */
    bool bNeedsSource = false;
    IPLSource NewSource = nullptr;
};

}
