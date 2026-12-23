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

#include "SteamAudioSettings.h"

namespace SteamAudio {

/** How much work simulation does. Set with SteamAudio.Quality; High is what the project settings say. */
struct FQuality
{
    /** 0 = Low, 1 = Medium, 2 = High, 3 = Epic. */
    static constexpr int32 Low = 0;
    static constexpr int32 Epic = 3;

    /** The highest level simulates this much longer, and checks this many times more occlusion samples, than the settings
        say. Buffers have this size at every level: sources and effects swap them, so they have to match. */
    static constexpr int32 MaxScale = 2;

    /** Without it, there is no reverb and there are no reflections. */
    bool bReverb = false;
    int32 Rays = 0;
    int32 Bounces = 0;
    float Duration = 0.0f;
    int32 OcclusionSamples = 0;

    /** Sounds with reflections of their own. */
    int32 ReflectingSounds = 0;

    /** The current level. Any thread. */
    static int32 GetLevel();

    static FQuality Get(int32 Level, const FSteamAudioSettings& Settings);

    /** Picks the level for this computer, unless a config or the user has. */
    static void SetDefaultLevel();
};

}
