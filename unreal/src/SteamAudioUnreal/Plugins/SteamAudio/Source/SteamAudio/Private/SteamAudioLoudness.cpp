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

#include "SteamAudioLoudness.h"
#include "ActiveSound.h"
#include "Audio.h"
#include "Sound/SoundBase.h"
#include "SteamAudioLoudnessPlugin.h"
#include "SteamAudioManager.h"
#include "SteamAudioQuality.h"

// ---------------------------------------------------------------------------------------------------------------------
// USteamAudioLoudnessSettings
// ---------------------------------------------------------------------------------------------------------------------

float USteamAudioLoudnessSettings::GetPlaybackLevelDb(float LoudnessDb, float Distance) const
{
    // Loudness is given at 1 m; closer than that, sources stop behaving like points.
    const float LevelDb = LoudnessDb - 20.0f * FMath::LogX(10.0f, FMath::Max(Distance, 100.0f) / 100.0f);
    const float CompressedDb = FMath::Min(LevelDb, CompressionThresholdDb) + FMath::Max(LevelDb - CompressionThresholdDb, 0.0f) / FMath::Max(CompressionRatio, 1.0f);
    return (LevelDb < HearingThresholdDb) ? -MAX_flt : CompressedDb - FullScaleDb;
}

float USteamAudioLoudnessSettings::GetGain(const USteamAudioLoudness& Loudness, float Distance) const
{
    const float LevelDb = GetPlaybackLevelDb(Loudness.LoudnessDb, Distance);
    if (LevelDb == -MAX_flt)
        return 0.0f;

    const float Fade = FMath::Clamp((MaxDistance - Distance) / (0.1f * MaxDistance), 0.0f, 1.0f);
    return Fade * FMath::Pow(10.0f, (LevelDb - Loudness.RecordedLevelDb) / 20.0f);
}

float USteamAudioLoudnessSettings::GetReverbSend(float LoudnessDb, float Distance) const
{
    const float DirectDb = GetPlaybackLevelDb(LoudnessDb, Distance);

    // Reflections arrive over a longer path than the direct sound. Use the level at that distance, so that loud sounds are
    // compressed by what their reverb does at the listener, and undo the distance that the simulated reverb already has.
    const float ReflectedDb = GetPlaybackLevelDb(LoudnessDb, FMath::Sqrt(FMath::Square(Distance) + FMath::Square(ReverbDistance)));
    if (DirectDb == -MAX_flt || ReflectedDb == -MAX_flt)
        return 0.0f;

    return FMath::Pow(10.0f, (ReflectedDb - DirectDb) / 20.0f) * ReverbDistance / 100.0f;
}

namespace SteamAudio {

// ---------------------------------------------------------------------------------------------------------------------
// FSteamAudioLoudnessPlugin
// ---------------------------------------------------------------------------------------------------------------------

void FSteamAudioLoudnessPlugin::GetSourceDataOverrides(const uint32 SourceId, const FTransform& InListenerTransform, FWaveInstance* InOutWaveInstance)
{
    USoundBase* Sound = (InOutWaveInstance && InOutWaveInstance->ActiveSound) ? InOutWaveInstance->ActiveSound->GetSound() : nullptr;
    const USteamAudioLoudness* Loudness = Sound ? Cast<USteamAudioLoudness>(Sound->GetAssetUserDataOfClass(USteamAudioLoudness::StaticClass())) : nullptr;
    if (!Loudness)
        return;

    const float Distance = FVector::Dist(InOutWaveInstance->Location, InListenerTransform.GetTranslation());
    const USteamAudioLoudnessSettings* Settings = GetDefault<USteamAudioLoudnessSettings>();
    InOutWaveInstance->SetDistanceAttenuation(Settings->GetGain(*Loudness, Distance));

    if (InOutWaveInstance->ReverbPluginSettings)
    {
        // The engine sends to the reverb after attenuation and occlusion, so walls muffle the reverb as well.
        InOutWaveInstance->bReverb = true;
        if (FQuality::GetLevel() == FQuality::Low)
        {
            InOutWaveInstance->ReverbSendLevel = 0.0f;
            FSteamAudioModule::GetManager().GetVoiceReflections().ReleaseVoice(SourceId);
            return;
        }
        InOutWaveInstance->ReverbSendLevel = Settings->GetReverbSend(Loudness->LoudnessDb, Distance);

        // Reflections of single sounds are simulated from the sound itself, so undo all of its distance.
        const float SourceGain = InOutWaveInstance->ReverbSendLevel * FMath::Sqrt(FMath::Square(Distance / Settings->ReverbDistance) + 1.0f);
        if (FSteamAudioModule::GetManager().GetVoiceReflections().UpdateVoice(SourceId, *InOutWaveInstance, Settings->GetPlaybackLevelDb(Loudness->LoudnessDb, Distance), SourceGain))
        {
            InOutWaveInstance->ReverbSendLevel = 0.0f;
        }
    }
}


// ---------------------------------------------------------------------------------------------------------------------
// FSteamAudioLoudnessPluginFactory
// ---------------------------------------------------------------------------------------------------------------------

FString FSteamAudioLoudnessPluginFactory::GetDisplayName()
{
    static FString DisplayName = FString(TEXT("Steam Audio Loudness"));
    return DisplayName;
}

bool FSteamAudioLoudnessPluginFactory::SupportsPlatform(const FString& PlatformName)
{
    return PlatformName == FString(TEXT("Windows")) ||
        PlatformName == FString(TEXT("Linux")) ||
        PlatformName == FString(TEXT("Mac")) ||
        PlatformName == FString(TEXT("Android")) ||
        PlatformName == FString(TEXT("IOS"));
}

TAudioSourceDataOverridePtr FSteamAudioLoudnessPluginFactory::CreateNewSourceDataOverridePlugin(FAudioDevice* OwningDevice)
{
    return TAudioSourceDataOverridePtr(new FSteamAudioLoudnessPlugin());
}

}
