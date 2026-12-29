#include "CryImporterModule.h"

#include "Components/StaticMeshComponent.h"
#include "Editor.h"
#include "Engine/Selection.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FoliageType_InstancedStaticMesh.h"
#include "InstancedFoliage.h"
#include "InstancedFoliageActor.h"
#include "LevelUtils.h"
#include "Materials/MaterialInterface.h"
#include "ScopedTransaction.h"

#define LOCTEXT_NAMESPACE "FCryImporterModule"

bool FCryImporterModule::ConvertSelectedStaticMeshesToFoliage()
{
    FoliageConversionError = LOCTEXT("FoliageNoMatchingActors", "Select one or more Static Mesh Actors that use the chosen mesh.");
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    USelection* Selection = GEditor ? GEditor->GetSelectedActors() : nullptr;
    if (!World || !Selection || Selection->Num() == 0)
    {
        return false;
    }

    UFoliageType_InstancedStaticMesh* SharedType = nullptr;
    if (!ConversionFoliageTypePath.IsNull())
    {
        SharedType = Cast<UFoliageType_InstancedStaticMesh>(ConversionFoliageTypePath.TryLoad());
        if (!IsValid(SharedType) || !SharedType->IsAsset() || !IsValid(SharedType->GetStaticMesh()))
        {
            FoliageConversionError = LOCTEXT("FoliageInvalidSharedType", "Choose a saved Foliage Type with a valid Static Mesh.");
            return false;
        }
    }
    else if (World->IsPartitionedWorld())
    {
        FoliageConversionError = LOCTEXT("FoliageWorldPartitionNeedsAsset", "World Partition requires a saved Foliage Type. Choose one that uses the mesh being converted.");
        return false;
    }

    TArray<AStaticMeshActor*> Candidates;
    for (FSelectionIterator It(*Selection); It; ++It)
    {
        AStaticMeshActor* Actor = Cast<AStaticMeshActor>(*It);
        if (!IsValid(Actor) || Actor->GetWorld() != World || FLevelUtils::IsLevelLocked(Actor->GetLevel()))
        {
            continue;
        }

        UStaticMeshComponent* Component = Actor->GetStaticMeshComponent();
        UStaticMesh* Mesh = Component ? Component->GetStaticMesh() : nullptr;
        if (IsValid(Mesh) && (!SharedType || SharedType->GetStaticMesh() == Mesh))
        {
            Candidates.Add(Actor);
        }
    }

    if (Candidates.IsEmpty())
    {
        return false;
    }

    const FScopedTransaction Transaction(LOCTEXT("CryImporterConvertToFoliageTx", "CryTools Convert to Foliage"));
    World->Modify();

    TMap<AInstancedFoliageActor*, TMap<UStaticMesh*, TArray<AStaticMeshActor*>>> Groups;
    for (AStaticMeshActor* Actor : Candidates)
    {
        UStaticMeshComponent* Component = Actor->GetStaticMeshComponent();
        AInstancedFoliageActor* FoliageActor = AInstancedFoliageActor::Get(
            World, true, Actor->GetLevel(), Component->GetComponentLocation());
        if (IsValid(FoliageActor))
        {
            Groups.FindOrAdd(FoliageActor).FindOrAdd(Component->GetStaticMesh()).Add(Actor);
        }
    }

    int32 Converted = 0;
    for (const auto& LevelGroup : Groups)
    {
        AInstancedFoliageActor* FoliageActor = LevelGroup.Key;
        for (const auto& MeshGroup : LevelGroup.Value)
        {
            UStaticMesh* Mesh = MeshGroup.Key;
            UFoliageType* Type = SharedType;
            FFoliageInfo* Info = nullptr;
            if (Type)
            {
                Info = FoliageActor->FindOrAddMesh(Type);
            }
            else
            {
                Type = FoliageActor->GetLocalFoliageTypeForSource(Mesh, &Info);
                if (!Type)
                {
                    Info = FoliageActor->AddMesh(Mesh, &Type);
                }
            }

            if (!Type || !Info)
            {
                UE_LOG(LogTemp, Warning, TEXT("CryTools: Could not obtain foliage info for '%s'."), *Mesh->GetPathName());
                continue;
            }

            const TArray<AStaticMeshActor*>& SourceActors = MeshGroup.Value;
            TArray<FFoliageInstance> Instances;
            Instances.SetNum(SourceActors.Num());
            TArray<const FFoliageInstance*> InstancePointers;
            InstancePointers.Reserve(Instances.Num());
            for (int32 Index = 0; Index < SourceActors.Num(); ++Index)
            {
                Instances[Index].SetInstanceWorldTransform(SourceActors[Index]->GetStaticMeshComponent()->GetComponentTransform());
                InstancePointers.Add(&Instances[Index]);
            }

            const int32 FirstNewIndex = Info->Instances.Num();
            Info->AddInstances(Type, InstancePointers);
            const int32 AddedCount = Info->Instances.Num() - FirstNewIndex;
            TArray<int32> RollbackIndices;
            if (AddedCount == SourceActors.Num())
            {
                for (int32 Index = 0; Index < SourceActors.Num(); ++Index)
                {
                    if (IsValid(SourceActors[Index]) && World->EditorDestroyActor(SourceActors[Index], true))
                    {
                        ++Converted;
                    }
                    else
                    {
                        RollbackIndices.Add(FirstNewIndex + Index);
                    }
                }
            }
            else
            {
                for (int32 Index = 0; Index < AddedCount; ++Index)
                {
                    RollbackIndices.Add(FirstNewIndex + Index);
                }
            }

            if (RollbackIndices.IsEmpty())
            {
                Info->Refresh(true, false);
            }
            else
            {
                Info->RemoveInstances(RollbackIndices, true);
            }
        }
    }

    GEditor->RedrawLevelEditingViewports();
    UE_LOG(LogTemp, Display, TEXT("CryTools: Converted %d of %d eligible actors into foliage."), Converted, Candidates.Num());
    FoliageConversionError = LOCTEXT("FoliageConvertFailed", "Could not replace any selected actors. Check the Output Log.");
    return Converted > 0;
}

bool FCryImporterModule::ConvertSelectedFoliageToStaticMeshes()
{
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (!World)
    {
        return false;
    }

    int32 Selected = 0;
    int32 Converted = 0;
    FScopedTransaction Transaction(LOCTEXT("CryImporterFoliageToActorsTx", "CryTools Convert Foliage to Static Mesh Actors"));
    World->Modify();

    for (TActorIterator<AInstancedFoliageActor> It(World); It; ++It)
    {
        AInstancedFoliageActor* FoliageActor = *It;
        if (FLevelUtils::IsLevelLocked(FoliageActor->GetLevel()))
        {
            continue;
        }

        FoliageActor->ForEachFoliageInfo([&](UFoliageType* Type, FFoliageInfo& Info)
        {
            Selected += Info.SelectedIndices.Num();
            const UFoliageType_InstancedStaticMesh* MeshType = Cast<UFoliageType_InstancedStaticMesh>(Type);
            UStaticMesh* Mesh = MeshType ? MeshType->GetStaticMesh() : nullptr;
            if (Info.SelectedIndices.IsEmpty() || !IsValid(Mesh))
            {
                return true;
            }

            FActorSpawnParameters SpawnParameters;
            SpawnParameters.OverrideLevel = FoliageActor->GetLevel();
            SpawnParameters.ObjectFlags |= RF_Transactional;
            SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

            const TArray<int32> SelectedIndices = Info.SelectedIndices.Array();
            TArray<int32> ReplacedIndices;
            ReplacedIndices.Reserve(SelectedIndices.Num());
            for (int32 Index : SelectedIndices)
            {
                if (!Info.Instances.IsValidIndex(Index))
                {
                    continue;
                }

                const FTransform Transform = Info.Instances[Index].GetInstanceWorldTransform();
                AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), Transform, SpawnParameters);
                if (!Actor)
                {
                    continue;
                }

                Actor->Modify();
                UStaticMeshComponent* Component = Actor->GetStaticMeshComponent();
                Component->Modify();
                if (!Component->SetStaticMesh(Mesh))
                {
                    World->EditorDestroyActor(Actor, true);
                    continue;
                }

                for (int32 SlotIndex = 0; SlotIndex < MeshType->OverrideMaterials.Num(); ++SlotIndex)
                {
                    if (UMaterialInterface* Material = MeshType->OverrideMaterials[SlotIndex])
                    {
                        Component->SetMaterial(SlotIndex, Material);
                    }
                }

                Actor->SetActorLabel(Mesh->GetName());
                ReplacedIndices.Add(Index);
            }

            if (!ReplacedIndices.IsEmpty())
            {
                Info.RemoveInstances(ReplacedIndices, true);
                Converted += ReplacedIndices.Num();
            }
            return true;
        });
    }

    if (Converted == 0)
    {
        Transaction.Cancel();
        return false;
    }

    GEditor->RedrawLevelEditingViewports();
    UE_LOG(LogTemp, Display, TEXT("CryTools: Converted %d of %d selected foliage instances into Static Mesh Actors."), Converted, Selected);
    return true;
}

#undef LOCTEXT_NAMESPACE
