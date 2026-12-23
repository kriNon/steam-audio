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


#include "SteamAudioQuality.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"

namespace SteamAudio {

static TAutoConsoleVariable<int32> CVarQuality(TEXT("SteamAudio.Quality"), 2,
    TEXT("How much work goes into occlusion, reverb and reflections. The default depends on the number of CPU cores.\n")
    TEXT("0: Low, no reverb  1: Medium  2: High  3: Epic"),
    ECVF_Scalability);

static TAutoConsoleVariable<int32> CVarReflectingSounds(TEXT("SteamAudio.ReflectingSounds"), -1,
    TEXT("How many looping or long sounds get reflections of their own, loudest first (up to 24). Other sounds share the reverb at the listener.\n")
    TEXT("-1: depends on SteamAudio.Quality"));

int32 FQuality::GetLevel()
{
    return FMath::Clamp(CVarQuality.GetValueOnAnyThread(), Low, Epic);
}

FQuality FQuality::Get(int32 Level, const FSteamAudioSettings& Settings)
{
    FQuality Quality;
    Quality.bReverb = Level > 0;
    switch (Level)
    {
    case 0:
        Quality.OcclusionSamples = 1;
        break;
    case 1:
        Quality.Rays = Settings.RealTimeRays / 4;
        Quality.Bounces = Settings.RealTimeBounces;
        Quality.Duration = Settings.RealTimeDuration / 2;
        Quality.OcclusionSamples = Settings.MaxOcclusionSamples / 2;
        break;
    case 2:
        Quality.Rays = Settings.RealTimeRays;
        Quality.Bounces = Settings.RealTimeBounces;
        Quality.Duration = Settings.RealTimeDuration;
        Quality.OcclusionSamples = Settings.MaxOcclusionSamples;
        Quality.ReflectingSounds = 8;
        break;
    default:
        Quality.Rays = Settings.RealTimeRays * 2;
        Quality.Bounces = Settings.RealTimeBounces;
        Quality.Duration = Settings.RealTimeDuration * MaxScale;
        Quality.OcclusionSamples = Settings.MaxOcclusionSamples * MaxScale;
        Quality.ReflectingSounds = 24;
        break;
    }
    Quality.Bounces = FMath::Max(Quality.Bounces, 1);
    Quality.OcclusionSamples = FMath::Max(Quality.OcclusionSamples, 1);

    const int32 ReflectingSounds = CVarReflectingSounds.GetValueOnAnyThread();
    if (Quality.bReverb && ReflectingSounds >= 0)
    {
        Quality.ReflectingSounds = ReflectingSounds;
    }
    return Quality;
}

void FQuality::SetDefaultLevel()
{
    // Unreal warns when a menu changes a variable that nothing has set yet, so this uses the next priority.
    if ((CVarQuality->GetFlags() & ECVF_SetByMask) == ECVF_SetByConstructor)
    {
        CVarQuality->Set(FPlatformMisc::NumberOfCores() <= 6 ? 1 : 2, ECVF_SetByScalability);
    }
}

}
