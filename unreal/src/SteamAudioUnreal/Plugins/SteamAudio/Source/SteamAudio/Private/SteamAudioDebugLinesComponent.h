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

#include "Components/LineBatchComponent.h"
#include "Components/PrimitiveComponent.h"
#include "SteamAudioDebugLinesComponent.generated.h"

/**
 * Draws lines as part of the scene. The engine's debug lines are drawn on top of the finished image instead, where they
 * don't line up with the world if the view uses lens distortion.
 */
UCLASS(NotBlueprintable, Transient)
class USteamAudioDebugLinesComponent : public UPrimitiveComponent
{
    GENERATED_BODY()

public:
    USteamAudioDebugLinesComponent();

    /** Replaces the lines. Only their start, end, color, thickness and depth priority are used. */
    void SetLines(TArray<FBatchedLine>&& InLines);

    virtual FPrimitiveSceneProxy* CreateSceneProxy() override;
    virtual FBoxSphereBounds CalcBounds(const FTransform& LocalToWorld) const override;

private:
    TArray<FBatchedLine> Lines;
};
