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
#include "Subsystems/WorldSubsystem.h"
#include "SteamAudioSceneSubsystem.generated.h"

class UActorComponent;
class UPrimitiveComponent;

namespace SteamAudio { class FSceneCollector; }

/**
 * Keeps the Steam Audio scene in sync with the collision of the world being played, so nothing has to be tagged or
 * exported: whatever a player bumps into also blocks and reflects sound.
 *
 * Static collision becomes one mesh per streamed level. Movable collision becomes one rigid mesh per attachment
 * hierarchy (a ship with everything bolted to it); parts that turn out to move on their own, such as a door, are split
 * off. Meshes are built on worker threads. Materials come from the "Material To Steam Audio Material Mapping" setting.
 *
 * Levels and actors that use exported Steam Audio geometry are left alone. Does nothing on a dedicated server.
 */
UCLASS()
class STEAMAUDIO_API USteamAudioSceneSubsystem : public UTickableWorldSubsystem
{
    GENERATED_BODY()

public:
    USteamAudioSceneSubsystem();
    virtual ~USteamAudioSceneSubsystem() override;

    virtual void OnWorldBeginPlay(UWorld& InWorld) override;
    virtual void Deinitialize() override;
    virtual void Tick(float DeltaTime) override;
    virtual TStatId GetStatId() const override;

    /** True once all collision found so far is in the scene that sound is traced against. */
    UFUNCTION(BlueprintCallable, Category = "Steam Audio")
    bool IsSceneUpToDate() const;

    /** Triangles in the scene, counting shared meshes once per use. */
    UFUNCTION(BlueprintCallable, Category = "Steam Audio")
    int32 GetNumTriangles() const;

    /** Separately placed meshes in the scene: streamed levels and moving objects. */
    UFUNCTION(BlueprintCallable, Category = "Steam Audio")
    int32 GetNumMeshes() const;

    /** Traces a single ray through the scene, for debugging and tests. */
    UFUNCTION(BlueprintCallable, Category = "Steam Audio")
    bool IsSoundBlocked(const FVector& From, const FVector& To) const;

protected:
    virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

private:
    TUniquePtr<SteamAudio::FSceneCollector> Collector;
};
