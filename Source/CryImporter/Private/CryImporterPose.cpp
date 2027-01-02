#include "CryImporterPose.h"

#include "Animation/AnimData/IAnimationDataController.h"
#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "Math/ScaleMatrix.h"
#include "Misc/DefaultValueHelper.h"
#include "Misc/Paths.h"
#include "XmlParser.h"

#define LOCTEXT_NAMESPACE "CryImporterPose"

namespace CryImporter
{
    static bool ReadCryModelTransform(const FXmlNode& Bone, const TCHAR* Prefix, FTransform& OutTransform)
    {
        FVector X, Y, Z, Position;
        const FString FieldPrefix(Prefix);
        if (!FDefaultValueHelper::ParseVector(Bone.GetAttribute(FieldPrefix + TEXT("X")), X) ||
            !FDefaultValueHelper::ParseVector(Bone.GetAttribute(FieldPrefix + TEXT("Y")), Y) ||
            !FDefaultValueHelper::ParseVector(Bone.GetAttribute(FieldPrefix + TEXT("Z")), Z) ||
            !FDefaultValueHelper::ParseVector(Bone.GetAttribute(FieldPrefix + TEXT("Pos")), Position) ||
            X.ContainsNaN() || Y.ContainsNaN() || Z.ContainsNaN() || Position.ContainsNaN())
        {
            return false;
        }

        const FMatrix CryMatrix(FPlane(X, 0.0), FPlane(Y, 0.0), FPlane(Z, 0.0), FPlane(Position * 100.0, 1.0));
        const double Determinant = CryMatrix.RotDeterminant();
        if (!FMath::IsFinite(Determinant) || FMath::IsNearlyZero(Determinant))
        {
            return false;
        }

        // Convert the model axes. The separate GRP actor transform supplies the global placement yaw.
        const FScaleMatrix MirrorY(FVector(1.0, -1.0, 1.0));
        OutTransform = FTransform(MirrorY * CryMatrix * MirrorY);
        return !OutTransform.ContainsNaN();
    }

    FGRPPoseSnapshots ReadGRPPoseSnapshots(const FString& GRPPath)
    {
        const FString Path = FPaths::ChangeExtension(GRPPath, TEXT("poses.xml"));
        if (!IFileManager::Get().FileExists(*Path))
        {
            return {};
        }

        const FXmlFile XML(Path, EConstructMethod::ConstructFromFile);
        const FXmlNode* Root = XML.GetRootNode();
        if (!XML.IsValid() || !Root || Root->GetTag() != TEXT("CryToolsPoses") || Root->GetAttribute(TEXT("Version")) != TEXT("1"))
        {
            UE_LOG(LogTemp, Warning, TEXT("CryImporter: Unsupported GRP pose file '%s'."), *Path);
            return {};
        }

        FGRPPoseSnapshots Snapshots;
        for (const FXmlNode* Object : Root->GetChildrenNodes())
        {
            FGuid Id;
            if (Object->GetTag() != TEXT("Object") || !FGuid::Parse(Object->GetAttribute(TEXT("Id")), Id))
            {
                continue;
            }

            // A repeated ID must not apply a pose to the wrong instance.
            if (FCrySkeletonPose* Existing = Snapshots.Find(Id))
            {
                Existing->Reset();
                UE_LOG(LogTemp, Warning, TEXT("CryImporter: Duplicate object ID in '%s': %s."), *Path, *Id.ToString());
                continue;
            }

            FCrySkeletonPose& Pose = Snapshots.Add(Id);
            for (const FXmlNode* Bone : Object->GetChildrenNodes())
            {
                const FString Name = Bone->GetAttribute(TEXT("Name"));
                FCryBonePose Track;
                if (Bone->GetTag() == TEXT("Bone") && !Name.IsEmpty() && Name.Len() < NAME_SIZE &&
                    ReadCryModelTransform(*Bone, TEXT("Ref"), Track.Reference) && ReadCryModelTransform(*Bone, TEXT(""), Track.Current))
                {
                    Pose.Add(FName(*Name), Track);
                }
            }
        }
        return Snapshots;
    }

    UAnimSequence* CreateGRPPoseSequence(USkeletalMesh& Mesh, const FCrySkeletonPose& Pose,
        const FGuid& ObjectId, const FString& SaveRoot)
    {
        USkeleton* Skeleton = Mesh.GetSkeleton();
        if (!Skeleton || Pose.IsEmpty())
        {
            return nullptr;
        }

        const FReferenceSkeleton& Ref = Mesh.GetRefSkeleton();
        const FReferenceSkeleton& SkeletonRef = Skeleton->GetReferenceSkeleton();
        const TArray<FTransform>& RefLocal = Ref.GetRawRefBonePose();
        TArray<FTransform> ReferenceModel;
        TArray<FTransform> PosedModel;
        ReferenceModel.Reserve(RefLocal.Num());
        PosedModel.Reserve(RefLocal.Num());
        TMap<FName, FTransform> Tracks;
        for (int32 Index = 0; Index < RefLocal.Num(); ++Index)
        {
            const FName Name = Ref.GetBoneName(Index);
            const int32 Parent = Ref.GetParentIndex(Index);
            const FTransform ParentRef = Parent == INDEX_NONE ? FTransform::Identity : ReferenceModel[Parent];
            const FTransform ParentPose = Parent == INDEX_NONE ? FTransform::Identity : PosedModel[Parent];
            const FTransform RefModel = RefLocal[Index] * ParentRef;
            ReferenceModel.Add(RefModel);

            if (const FCryBonePose* Bone = Pose.Find(Name); Bone && SkeletonRef.FindBoneIndex(Name) != INDEX_NONE)
            {
                // Apply the captured model-space change to Unreal's own reference axes for this bone.
                const FTransform BonePose = RefModel * (Bone->Reference.Inverse() * Bone->Current);
                PosedModel.Add(BonePose);
                Tracks.Add(Name, BonePose.GetRelativeTransform(ParentPose));
            }
            else
            {
                PosedModel.Add(RefLocal[Index] * ParentPose);
            }
        }
        if (Tracks.IsEmpty())
        {
            return nullptr;
        }

        FAssetToolsModule& Tools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools"));
        FString PackageName;
        FString AssetName;
        Tools.Get().CreateUniqueAssetName(SaveRoot / TEXT("Poses") / (Mesh.GetName() + TEXT("_Pose_") + ObjectId.ToString(EGuidFormats::Digits)),
            TEXT(""), PackageName, AssetName);
        UAnimSequence* Sequence = NewObject<UAnimSequence>(CreatePackage(*PackageName), *AssetName, RF_Public | RF_Standalone | RF_Transactional);
        Sequence->SetSkeleton(Skeleton);
        Sequence->SetPreviewMesh(&Mesh, false);

        IAnimationDataController& Controller = Sequence->GetController();
        Controller.InitializeModel();
        Controller.OpenBracket(LOCTEXT("CreateGRPPose", "Create GRP Pose"), false);
        Controller.SetFrameRate(FFrameRate(30, 1), false);
        Controller.SetNumberOfFrames(FFrameNumber(1), false);
        for (const auto& Track : Tracks)
        {
            const FTransform& Transform = Track.Value;
            if (Controller.AddBoneCurve(Track.Key, false))
            {
                Controller.SetBoneTrackKeys(Track.Key,
                    TArray<FVector>{Transform.GetLocation(), Transform.GetLocation()},
                    TArray<FQuat>{Transform.GetRotation(), Transform.GetRotation()},
                    TArray<FVector>{Transform.GetScale3D(), Transform.GetScale3D()}, false);
            }
        }
        Controller.NotifyPopulated();
        Controller.CloseBracket(false);
        Sequence->MarkPackageDirty();
        FAssetRegistryModule::AssetCreated(Sequence);
        return Sequence;
    }
}

#undef LOCTEXT_NAMESPACE
