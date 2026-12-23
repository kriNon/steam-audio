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

#include "CoreMinimal.h"
#include "Engine/AssetUserData.h"
#include "Engine/DeveloperSettings.h"
#include "SteamAudioLoudness.generated.h"

/**
 * Real-world loudness of a sound asset. Add to a sound's Asset User Data. Requires "Enable Source Data Override" in the
 * sound's attenuation settings, and the "Steam Audio Loudness" source data override plugin in the platform settings.
 *
 * All levels are the loudest short-term level, i.e. what a sound level meter shows as LAFmax. Published peak levels of
 * impulsive sounds are much higher, and must be converted first.
 */
UCLASS(meta = (DisplayName = "Steam Audio Loudness"))
class STEAMAUDIO_API USteamAudioLoudness : public UAssetUserData
{
    GENERATED_BODY()

public:
    /** How loud the real sound is, in dB SPL (A-weighted, fast, max), 1 m from the source. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Loudness", meta = (DisplayName = "Loudness (dB SPL at 1 m)", UIMin = "0", UIMax = "170"))
    float LoudnessDb = 80.0f;

    /** Where the loudness value comes from: a source, or "estimate". */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Loudness")
    FString Basis;

    /** How loud the asset plays without any distance attenuation, in dBFS (A-weighted, fast, max; mean square of 1 is 0
        dB). This includes the asset's own volume. Measured, not chosen. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "Loudness", meta = (DisplayName = "Recorded Level (dBFS)"))
    float RecordedLevelDb = 0.0f;
};

/**
 * The one curve that maps real sound levels at the listener to playback levels. Shared by all sounds.
 */
UCLASS(config = Engine, defaultconfig, meta = (DisplayName = "Steam Audio Loudness"))
class STEAMAUDIO_API USteamAudioLoudnessSettings : public UDeveloperSettings
{
    GENERATED_BODY()

public:
    /** Levels at the listener above this are compressed. Below it, 1 dB in is 1 dB out. */
    UPROPERTY(config, EditAnywhere, BlueprintReadOnly, Category = "Loudness", meta = (DisplayName = "Compression Threshold (dB SPL)"))
    float CompressionThresholdDb = 90.0f;

    /** Above the threshold, this many dB in become 1 dB out. */
    UPROPERTY(config, EditAnywhere, BlueprintReadOnly, Category = "Loudness", meta = (ClampMin = "1"))
    float CompressionRatio = 4.0f;

    /** The level, after compression, that plays at digital full scale. Raise it to make everything quieter. */
    UPROPERTY(config, EditAnywhere, BlueprintReadOnly, Category = "Loudness", meta = (DisplayName = "Full Scale (dB SPL)"))
    float FullScaleDb = 105.0f;

    /** Sounds below this level at the listener are silent. */
    UPROPERTY(config, EditAnywhere, BlueprintReadOnly, Category = "Loudness", meta = (DisplayName = "Hearing Threshold (dB SPL)"))
    float HearingThresholdDb = 25.0f;

    /** Nothing is heard beyond this distance (cm). Sounds fade out over the last tenth. */
    UPROPERTY(config, EditAnywhere, BlueprintReadOnly, Category = "Loudness", meta = (ClampMin = "100", Units = "cm"))
    float MaxDistance = 500000.0f;

    /** Reverb is simulated for a source at the listener. A source further away than the surfaces that reflect it is sent
        to the reverb more quietly; this is how far away those surfaces typically are. */
    UPROPERTY(config, EditAnywhere, BlueprintReadOnly, Category = "Loudness", meta = (ClampMin = "100", Units = "cm"))
    float ReverbDistance = 1000.0f;

    virtual FName GetCategoryName() const override { return FName(TEXT("Plugins")); }

    /** Playback level in dBFS of a sound with the given level at 1 m, heard from a distance in cm. */
    float GetPlaybackLevelDb(float LoudnessDb, float Distance) const;

    /** Linear gain that makes an asset play at its real level: inverse distance, curve, and recorded level combined. */
    float GetGain(const USteamAudioLoudness& Loudness, float Distance) const;

    /** How much louder a sound is sent to the listener's reverb than it is heard directly. */
    float GetReverbSend(float LoudnessDb, float Distance) const;
};
