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

// ---------------------------------------------------------------------------------------------------------------------
// FSteamAudioLoudnessPlugin
// ---------------------------------------------------------------------------------------------------------------------

/**
 * Replaces the distance attenuation of sounds that have a USteamAudioLoudness with their real level at the listener.
 */
class FSteamAudioLoudnessPlugin : public IAudioSourceDataOverride
{
public:
    /** Called before every volume update of a voice, including the first. */
    virtual void GetSourceDataOverrides(const uint32 SourceId, const FTransform& InListenerTransform, FWaveInstance* InOutWaveInstance) override;
};


// ---------------------------------------------------------------------------------------------------------------------
// FSteamAudioLoudnessPluginFactory
// ---------------------------------------------------------------------------------------------------------------------

class FSteamAudioLoudnessPluginFactory : public IAudioSourceDataOverrideFactory
{
public:
    /** Returns the name that should be shown in the platform settings. */
    virtual FString GetDisplayName() override;

    /** Returns true if the plugin supports the given platform. */
    virtual bool SupportsPlatform(const FString& PlatformName) override;

    /** Instantiates the plugin. */
    virtual TAudioSourceDataOverridePtr CreateNewSourceDataOverridePlugin(FAudioDevice* OwningDevice) override;
};

}
