#pragma once

#include "CoreMinimal.h"

class UAnimSequence;
class USkeletalMesh;

namespace CryImporter
{
    struct FCryBonePose
    {
        FTransform Reference;
        FTransform Current;
    };

    using FCrySkeletonPose = TMap<FName, FCryBonePose>;
    using FGRPPoseSnapshots = TMap<FGuid, FCrySkeletonPose>;

    FGRPPoseSnapshots ReadGRPPoseSnapshots(const FString& GRPPath);
    UAnimSequence* CreateGRPPoseSequence(USkeletalMesh& Mesh, const FCrySkeletonPose& Pose,
        const FGuid& ObjectId, const FString& SaveRoot);
}
