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

#include "SteamAudioDebugLinesComponent.h"

#include "PrimitiveDrawingUtils.h"
#include "PrimitiveSceneProxy.h"
#include "SceneManagement.h"

namespace SteamAudio {

class FDebugLinesProxy final : public FPrimitiveSceneProxy
{
public:
    FDebugLinesProxy(const UPrimitiveComponent* Component, const TArray<FBatchedLine>& InLines)
        : FPrimitiveSceneProxy(Component)
        , Lines(InLines)
    {
        bWillEverBeLit = false;
    }

    virtual SIZE_T GetTypeHash() const override
    {
        static size_t UniquePointer;
        return reinterpret_cast<size_t>(&UniquePointer);
    }

    virtual void GetDynamicMeshElements(const TArray<const FSceneView*>& Views, const FSceneViewFamily& ViewFamily, uint32 VisibilityMap, FMeshElementCollector& Collector) const override
    {
        for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
        {
            if (VisibilityMap & (1 << ViewIndex))
            {
                // Not GetDebugPDI: that one draws after lens distortion.
                FPrimitiveDrawInterface* PDI = Collector.GetPDI(ViewIndex);
                // Lines often lie exactly on a surface. Moving them towards the camera keeps them in front of it, without
                // changing where they appear on screen.
                constexpr double TowardsCamera = 0.003;
                const FVector Camera = Views[ViewIndex]->ViewMatrices.GetViewOrigin();
                for (const FBatchedLine& Line : Lines)
                {
                    PDI->DrawLine(FMath::Lerp(Line.Start, Camera, TowardsCamera), FMath::Lerp(Line.End, Camera, TowardsCamera), Line.Color, Line.DepthPriority, Line.Thickness);
                }
            }
        }
    }

    virtual FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override
    {
        FPrimitiveViewRelevance Relevance;
        Relevance.bDrawRelevance = IsShown(View);
        Relevance.bDynamicRelevance = true;
        Relevance.bRenderInMainPass = true;
        return Relevance;
    }

    virtual uint32 GetMemoryFootprint() const override
    {
        return sizeof(*this) + GetAllocatedSize() + Lines.GetAllocatedSize();
    }

private:
    TArray<FBatchedLine> Lines;
};

}

USteamAudioDebugLinesComponent::USteamAudioDebugLinesComponent()
{
    SetCollisionEnabled(ECollisionEnabled::NoCollision);
    SetGenerateOverlapEvents(false);
    CastShadow = false;
    bUseAsOccluder = false;
}

void USteamAudioDebugLinesComponent::SetLines(TArray<FBatchedLine>&& InLines)
{
    Lines = MoveTemp(InLines);
    UpdateBounds();
    MarkRenderStateDirty();
}

FPrimitiveSceneProxy* USteamAudioDebugLinesComponent::CreateSceneProxy()
{
    return Lines.IsEmpty() ? nullptr : new SteamAudio::FDebugLinesProxy(this, Lines);
}

FBoxSphereBounds USteamAudioDebugLinesComponent::CalcBounds(const FTransform& LocalToWorld) const
{
    FBox Box(ForceInit);
    for (const FBatchedLine& Line : Lines)
    {
        Box += Line.Start;
        Box += Line.End;
    }
    return Box.IsValid ? FBoxSphereBounds(Box) : FBoxSphereBounds(LocalToWorld.GetLocation(), FVector::ZeroVector, 0.0);
}
