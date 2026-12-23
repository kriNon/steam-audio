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


#include "SteamAudioVoiceReflections.h"
#include "ActiveSound.h"
#include "Audio.h"
#include "HAL/IConsoleManager.h"
#include "Sound/SoundBase.h"
#include "SteamAudioCommon.h"

namespace SteamAudio {

static TAutoConsoleVariable<int32> CVarReflectingSounds(TEXT("SteamAudio.ReflectingSounds"), 8,
    TEXT("How many looping or long sounds get reflections of their own, loudest first (up to 24). Other sounds share the reverb at the listener."));

/** Seconds. Shorter sounds are over before their reflections have been simulated. */
static constexpr float MinDuration = 3.0f;

/** A sound has to be this much louder to take a slot from another one. */
static constexpr float KeepSlotDb = 6.0f;

bool FVoiceReflections::UpdateVoice(uint32 VoiceId, const FWaveInstance& WaveInstance, float LevelDb, float Gain)
{
    const USoundBase* Sound = WaveInstance.ActiveSound ? WaveInstance.ActiveSound->GetSound() : nullptr;
    const bool bLong = Sound && (!Sound->IsOneShot() || (Sound->GetDuration() >= MinDuration && Sound->GetDuration() < INDEFINITELY_LOOPING_DURATION));
    if (!bLong || Gain <= 0.0f || CVarReflectingSounds.GetValueOnAnyThread() <= 0)
    {
        ReleaseVoice(VoiceId);
        return false;
    }

    FScopeLock ScopeLock(&Lock);
    FVoice& Voice = Voices.FindOrAdd(VoiceId);
    Voice.Position = WaveInstance.Location;
    Voice.LevelDb = LevelDb;
    Voice.Gain = Gain;
    return Voice.Slot != INDEX_NONE && Slots[Voice.Slot].bReady;
}

void FVoiceReflections::ReleaseVoice(uint32 VoiceId)
{
    FScopeLock ScopeLock(&Lock);
    FVoice Voice;
    if (Voices.RemoveAndCopyValue(VoiceId, Voice) && Voice.Slot != INDEX_NONE)
    {
        ClearSlot(Voice.Slot);
    }
}

void FVoiceReflections::ClearSlot(int32 Slot)
{
    // Leaves the input and ringing: those are for the submix to finish.
    Slots[Slot].VoiceId = INDEX_NONE;
    Slots[Slot].bSimulated = false;
    Slots[Slot].bReady = false;
    Slots[Slot].LastGain = 0.0f;
}

void FVoiceReflections::Write(uint32 VoiceId, const float* Interleaved, int32 NumFrames, int32 NumChannels)
{
    FScopeLock ScopeLock(&Lock);
    const FVoice* Voice = Voices.Find(VoiceId);
    if (!Voice || Voice->Slot == INDEX_NONE || !Slots[Voice->Slot].bReady)
    {
        return;
    }

    FSlot& Slot = Slots[Voice->Slot];
    Slot.Input.SetNumUninitialized(NumFrames);
    // The gain starts at zero for a new voice, which fades it in while the engine fades out its send to the shared reverb.
    const float GainStep = (Voice->Gain - Slot.LastGain) / NumFrames;
    float Gain = Slot.LastGain;
    for (int32 Frame = 0; Frame < NumFrames; ++Frame)
    {
        float Sum = 0.0f;
        for (int32 Channel = 0; Channel < NumChannels; ++Channel)
        {
            Sum += Interleaved[Frame * NumChannels + Channel];
        }
        Gain += GainStep;
        Slot.Input[Frame] = Sum / NumChannels * Gain;
    }
    Slot.LastGain = Voice->Gain;
    Slot.bHasInput = true;
    Slot.bRinging = true;
}

bool FVoiceReflections::Read(int32 SlotIndex, IPLAudioBuffer& Mono, FBlock& OutBlock)
{
    FScopeLock ScopeLock(&Lock);
    FSlot& Slot = Slots[SlotIndex];
    if (!Slot.bRinging || !Slot.Source)
    {
        return false;
    }

    OutBlock.Source = iplSourceRetain(Slot.Source);
    OutBlock.bHasInput = Slot.bHasInput && Slot.Input.Num() == Mono.numSamples;
    if (OutBlock.bHasInput)
    {
        FMemory::Memcpy(Mono.data[0], Slot.Input.GetData(), Mono.numSamples * sizeof(float));
    }
    else
    {
        FMemory::Memzero(Mono.data[0], Mono.numSamples * sizeof(float));
    }
    Slot.bHasInput = false;
    return true;
}

void FVoiceReflections::Finish(int32 Slot)
{
    FScopeLock ScopeLock(&Lock);
    Slots[Slot].bRinging = false;
}

void FVoiceReflections::PrepareSimulation(IPLSimulator Simulator, const IPLSimulationInputs& Defaults, int32 MaxSources)
{
    const int32 NumSlots = FMath::Clamp(CVarReflectingSounds.GetValueOnGameThread(), 0, FMath::Min(MaxSlots, MaxSources));

    // Creating a source allocates its whole response, so do one at a time, and without making the audio threads wait.
    IPLSource NewSource = nullptr;
    if (NumSources < NumSlots && NumSources < NumVoices)
    {
        IPLSourceSettings SourceSettings{};
        SourceSettings.flags = IPL_SIMULATIONFLAGS_REFLECTIONS;
        if (iplSourceCreate(Simulator, &SourceSettings, &NewSource) == IPL_STATUS_SUCCESS)
        {
            iplSourceAdd(NewSource, Simulator);
            iplSimulatorCommit(Simulator);
        }
    }

    FScopeLock ScopeLock(&Lock);
    if (NewSource)
    {
        Slots[NumSources++].Source = NewSource;
    }
    NumVoices = Voices.Num();

    // The last simulation has finished, so its results can be used.
    for (FSlot& Slot : Slots)
    {
        Slot.bReady = Slot.bSimulated;
    }

    TArray<TPair<float, uint32>, TInlineAllocator<64>> Loudest;
    for (const TPair<uint32, FVoice>& Voice : Voices)
    {
        Loudest.Emplace(Voice.Value.LevelDb + (Voice.Value.Slot != INDEX_NONE ? KeepSlotDb : 0.0f), Voice.Key);
    }
    Loudest.Sort([](const TPair<float, uint32>& A, const TPair<float, uint32>& B) { return A.Key > B.Key; });

    for (int32 Index = NumSlots; Index < Loudest.Num(); ++Index)
    {
        FVoice& Voice = Voices[Loudest[Index].Value];
        if (Voice.Slot != INDEX_NONE)
        {
            ClearSlot(Voice.Slot);
            Voice.Slot = INDEX_NONE;
        }
    }

    for (int32 Index = 0; Index < FMath::Min(NumSlots, Loudest.Num()); ++Index)
    {
        FVoice& Voice = Voices[Loudest[Index].Value];
        for (int32 Free = 0; Free < NumSlots && Voice.Slot == INDEX_NONE; ++Free)
        {
            FSlot& Slot = Slots[Free];
            if (!Slot.Source || Slot.VoiceId != INDEX_NONE || Slot.bRinging)
            {
                continue;
            }
            Slot.VoiceId = Loudest[Index].Value;
            Voice.Slot = Free;
        }
    }

    for (FSlot& Slot : Slots)
    {
        if (Slot.Source)
        {
            IPLSimulationInputs Inputs = Defaults;
            Inputs.flags = static_cast<IPLSimulationFlags>(0);
            Inputs.source.right = IPLVector3{ 1.0f, 0.0f, 0.0f };
            Inputs.source.up = IPLVector3{ 0.0f, 1.0f, 0.0f };
            Inputs.source.ahead = IPLVector3{ 0.0f, 0.0f, -1.0f };
            if (Slot.VoiceId != INDEX_NONE)
            {
                Inputs.flags = IPL_SIMULATIONFLAGS_REFLECTIONS;
                Inputs.source.origin = ConvertVector(Voices[Slot.VoiceId].Position);
                Slot.bSimulated = true;
            }
            iplSourceSetInputs(Slot.Source, IPL_SIMULATIONFLAGS_REFLECTIONS, &Inputs);
        }
    }
}

void FVoiceReflections::ShutDown(IPLSimulator Simulator)
{
    FScopeLock ScopeLock(&Lock);
    Voices.Empty();
    for (FSlot& Slot : Slots)
    {
        if (Slot.Source)
        {
            iplSourceRemove(Slot.Source, Simulator);
            iplSourceRelease(&Slot.Source);
        }
        Slot = FSlot();
    }
    NumSources = 0;
    NumVoices = 0;
}

}
