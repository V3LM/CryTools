#include "CryImporterModule.h"
#include "CryImporterPose.h"

#include "Algo/AllOf.h"
#include "Animation/AnimSequence.h"
#include "Animation/SkeletalMeshActor.h"
#include "AssetToolsModule.h"
#include "AssetImportTask.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "DesktopPlatformModule.h"
#include "Editor.h"
#include "Engine/Selection.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshSocket.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/Commands/UIAction.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "IDesktopPlatform.h"
#include "Input/Reply.h"
#include "JsonObjectConverter.h"
#include "Math/Transform.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Misc/FileHelper.h"
#include "Misc/DefaultValueHelper.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/Guid.h"
#include "Modules/ModuleManager.h"
#include "Landscape.h"
#include "LandscapeEdit.h"
#include "LandscapeProxy.h"
#include "LevelUtils.h"
#include "Misc/ScopedSlowTask.h"
#include "Misc/EngineVersionComparison.h"
#if !UE_VERSION_OLDER_THAN(5, 6, 0)
#include "LandscapeEditLayer.h"
#endif
#include "ScopedTransaction.h"
#include "Subsystems/UnrealEditorSubsystem.h"
#include "ToolMenus.h"
#include "Widgets/Docking/SDockTab.h"
#include "XmlParser.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/Skeleton.h"
#include "Misc/AutomationTest.h"
#include "Tests/AutomationEditorCommon.h"
#endif

#define LOCTEXT_NAMESPACE "FCryImporterModule"

namespace CryImporter
{
    static const FName MainTabName(TEXT("CryImporter.MainTab"));
    static const FName LandscapeSmoothingLayerName(TEXT("CryTools Smooth"));
    static constexpr bool bUseLegacyRotationFallback = false;
    // Pipeline helper: apply one global rotation to every spawned placement actor.
    static constexpr float GlobalYawOffsetDeg = 90.0f;
    // GRP global vertical correction for this project setup.
    static constexpr float GRPGlobalZOffset = -12848.0f;
    static const FVector2D GRPGlobalXYOffset(-1386.0f, -566.0f);
    // Project-specific world offset so imported Cry placements line up with the shifted UE landscape.
    static const FVector GlobalPlacementOffset(-1386.0f, -566.0f, -12848.0f);

    static FString NormalizePathKey(FString InPath)
    {
        InPath.ReplaceInline(TEXT("\\"), TEXT("/"));
        InPath = InPath.ToLower();
        while (InPath.Contains(TEXT("//")))
        {
            InPath.ReplaceInline(TEXT("//"), TEXT("/"));
        }

        while (InPath.RemoveFromStart(TEXT("/")))
        {
        }

        while (InPath.RemoveFromStart(TEXT("./")))
        {
        }

        if (InPath.EndsWith(TEXT(".cgf")) || InPath.EndsWith(TEXT(".cga")) || InPath.EndsWith(TEXT(".bld")))
        {
            InPath = FPaths::GetPath(InPath) / FPaths::GetBaseFilename(InPath);
        }

        // Unreal assets often normalize dots/dashes/spaces in names.
        InPath.ReplaceInline(TEXT("."), TEXT("_"));
        InPath.ReplaceInline(TEXT("-"), TEXT("_"));
        InPath.ReplaceInline(TEXT(" "), TEXT("_"));

        while (InPath.Contains(TEXT("__")))
        {
            InPath.ReplaceInline(TEXT("__"), TEXT("_"));
        }

        if (InPath.StartsWith(TEXT("game/")))
        {
            InPath.RightChopInline(5, EAllowShrinking::No);
        }

        return InPath;
    }

    static FString ExtractEntityModelPathFromNode(const FXmlNode* Node)
    {
        if (!Node)
        {
            return FString();
        }

        // Cry entity-placed static meshes are commonly stored under child properties
        // rather than Object Prefab (for example objModel/fileModel/model).
        static const TCHAR* CandidateKeys[] = {
            TEXT("objModel"),
            TEXT("fileModel"),
            TEXT("fileModel01"),
            TEXT("fileModel1"),
            TEXT("fileModel2"),
            TEXT("fileModel3"),
            TEXT("fileGunModel"),
            TEXT("fileHelmetModel"),
            TEXT("fileObject"),
            TEXT("model"),
            TEXT("Model"),
            TEXT("object_Model"),
            TEXT("object_ModelDestroyed"),
            TEXT("geometry"),
            TEXT("Geometry")
        };

        for (const TCHAR* Key : CandidateKeys)
        {
            const FString Value = Node->GetAttribute(Key).TrimStartAndEnd();
            if (!Value.IsEmpty())
            {
                return Value;
            }
        }

        for (const FXmlNode* ChildNode : Node->GetChildrenNodes())
        {
            if (!ChildNode)
            {
                continue;
            }

            const FString ChildValue = ExtractEntityModelPathFromNode(ChildNode);
            if (!ChildValue.IsEmpty())
            {
                return ChildValue;
            }
        }

        return FString();
    }

    static FString ExtractEntityModelPath(const FXmlNode* ObjectNode)
    {
        return ExtractEntityModelPathFromNode(ObjectNode);
    }

    static FString NormalizeNameKey(FString InName)
    {
        InName = InName.ToLower();
        InName.ReplaceInline(TEXT("."), TEXT("_"));
        InName.ReplaceInline(TEXT("-"), TEXT("_"));
        InName.ReplaceInline(TEXT(" "), TEXT("_"));

        while (InName.Contains(TEXT("__")))
        {
            InName.ReplaceInline(TEXT("__"), TEXT("_"));
        }

        return InName;
    }

    static FString NormalizePrototypeId(FString InId)
    {
        InId = InId.TrimStartAndEnd().ToLower();
        InId.RemoveFromStart(TEXT("{"));
        InId.RemoveFromEnd(TEXT("}"));
        return InId;
    }

    static FString StripEntityInstanceNumber(FString InName)
    {
        InName = InName.TrimStartAndEnd();
        int32 EndIndex = InName.Len();
        while (EndIndex > 0 && FChar::IsDigit(InName[EndIndex - 1]))
        {
            --EndIndex;
        }

        return EndIndex > 0 ? InName.Left(EndIndex) : InName;
    }

    struct FEntityPrototypeModelMaps
    {
        TMap<FString, FString> ModelByPrototypeId;
        TMap<FString, FString> ModelByName;
        int32 LoadedPrototypeCount = 0;
        int32 LoadedFileCount = 0;
        int32 EmbeddedPrototypeCount = 0;
    };

    struct FEmbeddedEntityPrototypeModelEntry
    {
        const TCHAR* PrototypeId;
        const TCHAR* Name;
        const TCHAR* ModelPath;
    };

#include "CryEntityPrototypeModels.inl"

    static void AddEntityPrototypeModelMapping(
        FEntityPrototypeModelMaps& OutMaps,
        const FString& PrototypeId,
        const FString& PrototypeName,
        const FString& ModelPath)
    {
        if (ModelPath.IsEmpty())
        {
            return;
        }

        const FString NormalizedPrototypeId = NormalizePrototypeId(PrototypeId);
        if (!NormalizedPrototypeId.IsEmpty())
        {
            OutMaps.ModelByPrototypeId.Add(NormalizedPrototypeId, ModelPath);
        }

        const FString CleanPrototypeName = PrototypeName.TrimStartAndEnd();
        if (!CleanPrototypeName.IsEmpty())
        {
            OutMaps.ModelByName.Add(NormalizeNameKey(CleanPrototypeName), ModelPath);
        }
    }

    static void AddEmbeddedEntityPrototypeModels(FEntityPrototypeModelMaps& OutMaps)
    {
        for (const FEmbeddedEntityPrototypeModelEntry& Entry : GEmbeddedEntityPrototypeModels)
        {
            AddEntityPrototypeModelMapping(OutMaps, Entry.PrototypeId, Entry.Name, Entry.ModelPath);
            ++OutMaps.EmbeddedPrototypeCount;
        }
    }

    static void AddEntityLibraryCandidateDirectories(const FString& GRPFilePath, TArray<FString>& OutDirectories)
    {
        auto AddDirectory = [&OutDirectories](const FString& Directory)
        {
            if (!Directory.IsEmpty() && IFileManager::Get().DirectoryExists(*Directory))
            {
                OutDirectories.AddUnique(FPaths::ConvertRelativePathToFull(Directory));
            }
        };

        const FString GRPDirectory = FPaths::GetPath(GRPFilePath);
        AddDirectory(FPaths::Combine(GRPDirectory, TEXT("../../Editor/EntityLibrary")));
        AddDirectory(FPaths::Combine(GRPDirectory, TEXT("../../../Editor/EntityLibrary")));
        AddDirectory(TEXT("E:/GamesLibrary/nosteam/Far Cry/Editor/EntityLibrary"));
    }

    static void LoadEntityPrototypeModelsFromNode(
        const FXmlNode* Node,
        FEntityPrototypeModelMaps& OutMaps)
    {
        if (!Node)
        {
            return;
        }

        if (Node->GetTag() == TEXT("EntityPrototype"))
        {
            const FString ModelPath = ExtractEntityModelPath(Node);
            if (!ModelPath.IsEmpty())
            {
                const FString PrototypeName = Node->GetAttribute(TEXT("Name")).TrimStartAndEnd();
                const FString PrototypeId = NormalizePrototypeId(Node->GetAttribute(TEXT("Id")));

                AddEntityPrototypeModelMapping(OutMaps, PrototypeId, PrototypeName, ModelPath);
                ++OutMaps.LoadedPrototypeCount;
            }
        }

        for (const FXmlNode* ChildNode : Node->GetChildrenNodes())
        {
            LoadEntityPrototypeModelsFromNode(ChildNode, OutMaps);
        }
    }

    static FEntityPrototypeModelMaps LoadEntityPrototypeModelMaps(const FString& GRPFilePath)
    {
        FEntityPrototypeModelMaps Maps;
        AddEmbeddedEntityPrototypeModels(Maps);

        TArray<FString> EntityLibraryDirectories;
        AddEntityLibraryCandidateDirectories(GRPFilePath, EntityLibraryDirectories);

        TArray<FString> XmlFiles;
        for (const FString& Directory : EntityLibraryDirectories)
        {
            TArray<FString> DirectoryXmlFiles;
            IFileManager::Get().FindFilesRecursive(
                DirectoryXmlFiles,
                *Directory,
                TEXT("*.xml"),
                true,
                false);

            for (const FString& XmlFilePath : DirectoryXmlFiles)
            {
                XmlFiles.AddUnique(XmlFilePath);
            }
        }

        for (const FString& XmlFilePath : XmlFiles)
        {
            FString XmlContent;
            if (!FFileHelper::LoadFileToString(XmlContent, *XmlFilePath))
            {
                continue;
            }

            FXmlFile XmlFile(XmlContent, EConstructMethod::ConstructFromBuffer);
            if (!XmlFile.IsValid() || !XmlFile.GetRootNode())
            {
                continue;
            }

            ++Maps.LoadedFileCount;
            LoadEntityPrototypeModelsFromNode(XmlFile.GetRootNode(), Maps);
        }

        return Maps;
    }

    static FString SanitizeAssetSearchRootPath(FString InPath)
    {
        InPath = InPath.TrimStartAndEnd();
        InPath.ReplaceInline(TEXT("\\"), TEXT("/"));

        if (InPath.IsEmpty())
        {
            return TEXT("/Game/Objects");
        }

        if (!InPath.StartsWith(TEXT("/")))
        {
            InPath = TEXT("/") + InPath;
        }

        if (!InPath.StartsWith(TEXT("/Game"), ESearchCase::IgnoreCase))
        {
            FString Stripped = InPath;
            Stripped.RemoveFromStart(TEXT("/"));
            InPath = TEXT("/Game/") + Stripped;
        }

        while (InPath.EndsWith(TEXT("/")) && InPath.Len() > 1)
        {
            InPath.LeftChopInline(1, EAllowShrinking::No);
        }

        return InPath;
    }

    static FString SanitizeImportSaveRootPath(FString InPath)
    {
        InPath = InPath.TrimStartAndEnd();
        InPath.ReplaceInline(TEXT("\\"), TEXT("/"));

        if (InPath.IsEmpty())
        {
            return TEXT("/Game/CryImported");
        }

        if (!InPath.StartsWith(TEXT("/")))
        {
            InPath = TEXT("/") + InPath;
        }

        if (!InPath.StartsWith(TEXT("/Game"), ESearchCase::IgnoreCase))
        {
            FString Stripped = InPath;
            Stripped.RemoveFromStart(TEXT("/"));
            InPath = TEXT("/Game/") + Stripped;
        }

        while (InPath.EndsWith(TEXT("/")) && InPath.Len() > 1)
        {
            InPath.LeftChopInline(1, EAllowShrinking::No);
        }

        return InPath;
    }

    static FString SanitizeAssetName(FString InName)
    {
        InName = InName.TrimStartAndEnd();
        if (InName.IsEmpty())
        {
            return TEXT("CryAsset");
        }

        for (int32 Index = 0; Index < InName.Len(); ++Index)
        {
            const TCHAR Char = InName[Index];
            if (!FChar::IsAlnum(Char) && Char != TCHAR('_'))
            {
                InName[Index] = TCHAR('_');
            }
        }

        while (InName.Contains(TEXT("__")))
        {
            InName.ReplaceInline(TEXT("__"), TEXT("_"));
        }

        while (InName.StartsWith(TEXT("_")))
        {
            InName.RightChopInline(1, EAllowShrinking::No);
        }

        while (InName.EndsWith(TEXT("_")))
        {
            InName.LeftChopInline(1, EAllowShrinking::No);
        }

        if (InName.IsEmpty())
        {
            InName = TEXT("CryAsset");
        }

        if (!FChar::IsAlpha(InName[0]))
        {
            InName = TEXT("A_") + InName;
        }

        return InName;
    }

    static void AddUniqueString(TArray<FString>& Values, const FString& Value)
    {
        if (!Value.IsEmpty())
        {
            Values.AddUnique(Value);
        }
    }

    static bool IsCollisionLikeMarker(const FString& InValue)
    {
        const FString Lower = InValue.ToLower();
        return Lower.Contains(TEXT("nodraw"))
            || Lower.Contains(TEXT("no_draw"))
            || Lower.Contains(TEXT("mat_nodraw"))
            || Lower.Contains(TEXT("mat_obstruct"))
            || Lower.Contains(TEXT("obstruct"));
    }

    static void AddTagIfMissing(AActor* Actor, const FString& InTagValue)
    {
        if (!Actor || InTagValue.IsEmpty())
        {
            return;
        }

        const FName TagName(*InTagValue);
        Actor->Tags.AddUnique(TagName);
    }

    static bool TryGetLandscapeCenterXY(UWorld* World, FVector2D& OutCenterXY)
    {
        if (!World)
        {
            return false;
        }

        bool bFoundAny = false;
        double BestArea = -1.0;
        FVector BestCenter = FVector::ZeroVector;

        for (TActorIterator<ALandscapeProxy> It(World); It; ++It)
        {
            ALandscapeProxy* Proxy = *It;
            if (!IsValid(Proxy))
            {
                continue;
            }

            const FBox Bounds = Proxy->GetComponentsBoundingBox(true);
            if (!Bounds.IsValid)
            {
                continue;
            }

            const FVector Size = Bounds.GetSize();
            const double Area = static_cast<double>(Size.X) * static_cast<double>(Size.Y);
            if (Area > BestArea)
            {
                BestArea = Area;
                BestCenter = Bounds.GetCenter();
                bFoundAny = true;
            }
        }

        if (!bFoundAny)
        {
            return false;
        }

        OutCenterXY = FVector2D(BestCenter.X, BestCenter.Y);
        return true;
    }

    static bool TryGetLandscapeCenterXYForProxy(ALandscapeProxy* Proxy, FVector2D& OutCenterXY)
    {
        if (!IsValid(Proxy))
        {
            return false;
        }

        const FBox Bounds = Proxy->GetComponentsBoundingBox(true);
        if (!Bounds.IsValid)
        {
            return false;
        }

        const FVector Center = Bounds.GetCenter();
        OutCenterXY = FVector2D(Center.X, Center.Y);
        return true;
    }

    static FString ExtractCryPrefabPathFromDiskPath(const FString& InFilePath, const FString& InGameRoot)
    {
        FString Normalized = InFilePath;
        Normalized.ReplaceInline(TEXT("\\"), TEXT("/"));

        const FString Lower = Normalized.ToLower();
        const int32 ObjectsIdx = Lower.Find(TEXT("/objects/"));
        if (ObjectsIdx != INDEX_NONE)
        {
            return Normalized.Mid(ObjectsIdx + 1);
        }

        if (!InGameRoot.IsEmpty())
        {
            FString GameRoot = InGameRoot;
            GameRoot.ReplaceInline(TEXT("\\"), TEXT("/"));
            while (GameRoot.EndsWith(TEXT("/")))
            {
                GameRoot.LeftChopInline(1, EAllowShrinking::No);
            }

            const FString LowerRoot = GameRoot.ToLower();
            if (Lower.StartsWith(LowerRoot))
            {
                FString Relative = Normalized.Mid(GameRoot.Len());
                while (Relative.StartsWith(TEXT("/")))
                {
                    Relative.RightChopInline(1, EAllowShrinking::No);
                }

                return Relative;
            }
        }

        return FPaths::GetCleanFilename(InFilePath);
    }

    static FString BuildAssetPathKey(const FAssetData& Asset)
    {
        return NormalizePathKey(Asset.PackagePath.ToString() / Asset.AssetName.ToString());
    }

    static TArray<FString> BuildPrefabPathKeyVariants(const FString& PrefabPath)
    {
        TArray<FString> Keys;

        const FString Normalized = NormalizePathKey(PrefabPath);
        AddUniqueString(Keys, Normalized);

        const FString PathPart = FPaths::GetPath(Normalized);
        const FString BaseName = FPaths::GetBaseFilename(Normalized);
        AddUniqueString(Keys, PathPart / NormalizeNameKey(BaseName));

        FString WithoutObjects = Normalized;
        if (WithoutObjects.RemoveFromStart(TEXT("objects/")))
        {
            AddUniqueString(Keys, WithoutObjects);
        }

        return Keys;
    }

    static TArray<FString> BuildShortNameVariants(const FString& PrefabPath)
    {
        TArray<FString> Keys;
        const FString BaseName = FPaths::GetBaseFilename(PrefabPath);

        AddUniqueString(Keys, BaseName.ToLower());
        AddUniqueString(Keys, NormalizeNameKey(BaseName));

        return Keys;
    }

    template <typename AssetType>
    static void IndexMeshAsset(const FAssetData& Asset, AssetType* Mesh,
        TMap<FString, AssetType*>& MeshByPathKey, TMultiMap<FString, AssetType*>& MeshByShortName)
    {
        MeshByPathKey.Add(BuildAssetPathKey(Asset), Mesh);
        TArray<FString> NameVariants;
        AddUniqueString(NameVariants, Asset.AssetName.ToString().ToLower());
        AddUniqueString(NameVariants, NormalizeNameKey(Asset.AssetName.ToString()));
        for (const FString& NameKey : NameVariants)
        {
            MeshByShortName.Add(NameKey, Mesh);
        }
    }

    template <typename AssetType>
    static bool TryResolveMeshByCryPath(
        const FString& PrefabPath,
        const TMap<FString, AssetType*>& MeshByPathKey,
        const TMultiMap<FString, AssetType*>& MeshByShortName,
        AssetType*& OutMesh)
    {
        OutMesh = nullptr;

        const TArray<FString> PathKeys = BuildPrefabPathKeyVariants(PrefabPath);
        for (const FString& PathKey : PathKeys)
        {
            if (AssetType* const* FoundByPath = MeshByPathKey.Find(PathKey))
            {
                OutMesh = *FoundByPath;
                return true;
            }
        }

        TArray<AssetType*> CandidatesUnique;
        const TArray<FString> NameKeys = BuildShortNameVariants(PrefabPath);
        for (const FString& NameKey : NameKeys)
        {
            TArray<AssetType*> Candidates;
            MeshByShortName.MultiFind(NameKey, Candidates);
            for (AssetType* Candidate : Candidates)
            {
                CandidatesUnique.AddUnique(Candidate);
            }
        }

        if (CandidatesUnique.Num() == 1)
        {
            OutMesh = CandidatesUnique[0];
            return true;
        }

        if (CandidatesUnique.Num() > 1)
        {
            UE_LOG(LogTemp, Warning,
                TEXT("CryImporter: Ambiguous short-name match for '%s' (%d candidates). Use a matching asset path."),
                *FPaths::GetBaseFilename(PrefabPath),
                CandidatesUnique.Num());
        }

        return false;
    }

    static bool TryParseFloat(const FString& InValue, float& OutValue)
    {
        if (InValue.IsEmpty())
        {
            OutValue = 0.0f;
            return false;
        }

        if (!FDefaultValueHelper::ParseFloat(InValue, OutValue))
        {
            OutValue = 0.0f;
            return false;
        }

        return true;
    }

    static bool ParseVector3Csv(const FString& InValue, FVector& OutVector)
    {
        TArray<FString> Values;
        InValue.ParseIntoArray(Values, TEXT(","), true);

        if (Values.Num() != 3)
        {
            OutVector = FVector::ZeroVector;
            return false;
        }

        OutVector.X = FCString::Atof(*Values[0]);
        OutVector.Y = FCString::Atof(*Values[1]);
        OutVector.Z = FCString::Atof(*Values[2]);
        return true;
    }

    static FVector ConvertCryPositionToUE(const FVector& CryPos)
    {
        return FVector(CryPos.X * 100.0f, -CryPos.Y * 100.0f, CryPos.Z * 100.0f);
    }

    static FVector ApplyGlobalGroupYawToPosition(const FVector& LocalUEPosition)
    {
        return FRotator(0.0f, GlobalYawOffsetDeg, 0.0f).RotateVector(LocalUEPosition);
    }

    static FVector ConvertCryScaleToUE(const FVector& CryScale)
    {
        // Keep same behavior as GRP import scale conversion for parity between formats.
        return CryScale;
    }

    static FMatrix BuildCryRotationMatrixXYZ(const FVector& CryAnglesDeg)
    {
        const FQuat Qx(FVector::XAxisVector, FMath::DegreesToRadians(CryAnglesDeg.X));
        const FQuat Qy(FVector::YAxisVector, FMath::DegreesToRadians(CryAnglesDeg.Y));
        const FQuat Qz(FVector::ZAxisVector, FMath::DegreesToRadians(CryAnglesDeg.Z));

        return FTransform(Qx).ToMatrixNoScale()
            * FTransform(Qy).ToMatrixNoScale()
            * FTransform(Qz).ToMatrixNoScale();
    }

    static FRotator ConvertCryAnglesToUERotator(const FVector& CryAnglesDeg)
    {
        const FMatrix MirrorY = FScaleMatrix(FVector(1.0f, -1.0f, 1.0f));
        const FMatrix CryRotation = BuildCryRotationMatrixXYZ(CryAnglesDeg);
        const FMatrix UERotation = MirrorY * CryRotation * MirrorY;

        return FQuat(UERotation).Rotator().GetNormalized();
    }

    static FRotator ConvertCryAnglesLegacy(const FVector& CryAnglesDeg)
    {
        return FRotator(CryAnglesDeg.X, -CryAnglesDeg.Z, CryAnglesDeg.Y);
    }

    static FRotator ApplyGlobalGroupYawToRotation(const FRotator& InRotation)
    {
        const FQuat GlobalYawQuat(FVector::UpVector, FMath::DegreesToRadians(GlobalYawOffsetDeg));
        return (GlobalYawQuat * InRotation.Quaternion()).Rotator().GetNormalized();
    }

    static FVector BuildFinalGRPPlacementLocation(const FVector& CryPos)
    {
        const FVector LocalPosition = ConvertCryPositionToUE(CryPos);
        return ApplyGlobalGroupYawToPosition(LocalPosition) + FVector(0.0f, 0.0f, GRPGlobalZOffset);
    }

    static FRotator BuildFinalGRPPlacementRotation(const FVector& CryAnglesDeg)
    {
        FRotator Rotation = ConvertCryAnglesToUERotator(CryAnglesDeg);
        if (bUseLegacyRotationFallback)
        {
            Rotation = ConvertCryAnglesLegacy(CryAnglesDeg);
        }

        return ApplyGlobalGroupYawToRotation(Rotation);
    }

    static FVector BuildFinalPlacementLocation(const FVector& CryPos)
    {
        const FVector LocalPosition = ConvertCryPositionToUE(CryPos);
        return ApplyGlobalGroupYawToPosition(LocalPosition) + GlobalPlacementOffset;
    }

    static FRotator BuildFinalPlacementRotation(const FVector& CryAnglesDeg)
    {
        FRotator Rotation = ConvertCryAnglesToUERotator(CryAnglesDeg);
        if (bUseLegacyRotationFallback)
        {
            Rotation = ConvertCryAnglesLegacy(CryAnglesDeg);
        }

        return ApplyGlobalGroupYawToRotation(Rotation);
    }

    static FVector CalibratePlacementPosition(FVector Location, const FVector2D& Scale, const FVector2D& Offset)
    {
        // Keep the legacy XY offset as the origin of the placement scale.
        Location.X += (Location.X - GlobalPlacementOffset.X) * (Scale.X - 1.0) + Offset.X;
        Location.Y += (Location.Y - GlobalPlacementOffset.Y) * (Scale.Y - 1.0) + Offset.Y;
        return Location;
    }

    static ALandscape* FindSelectedLandscape()
    {
        USelection* Selection = GEditor ? GEditor->GetSelectedActors() : nullptr;
        if (!Selection)
        {
            return nullptr;
        }

        ALandscape* Landscape = nullptr;
        for (FSelectionIterator It(*Selection); It; ++It)
        {
            ALandscapeProxy* Proxy = Cast<ALandscapeProxy>(*It);
            ALandscape* Owner = IsValid(Proxy) ? Proxy->GetLandscapeActor() : nullptr;
            if (!IsValid(Owner))
            {
                continue;
            }
            if (Landscape && Landscape != Owner)
            {
                return nullptr;
            }
            Landscape = Owner;
        }
        return Landscape;
    }

    static bool IsLandscapeSmoothingLayer(FName LayerName)
    {
        const FString Name = LayerName.ToString();
        const FString Prefix = LandscapeSmoothingLayerName.ToString();
        // Unreal appended a numeric suffix when older CryTools versions created repeated layers.
        return Name.StartsWith(Prefix) && Algo::AllOf(FStringView(Name).RightChop(Prefix.Len()),
            [](TCHAR Character) { return FChar::IsDigit(Character); });
    }

    static bool HasSeparateLayerHeightmaps(const ULandscapeInfo& Info, const FGuid& LayerGuid)
    {
        return LayerGuid.IsValid() && Algo::AllOf(Info.XYtoComponentMap, [&LayerGuid](const auto& Entry)
        {
            const ULandscapeComponent* Component = Entry.Value;
            const UTexture2D* LayerHeightmap = Component->GetHeightmap(LayerGuid);
            return LayerHeightmap && LayerHeightmap != Component->GetHeightmap();
        });
    }

    struct FGRPLocalPlacement
    {
        FTransform Transform;
        bool bHasPosition = false;
    };

    static FGRPLocalPlacement ReadGRPLocalPlacement(const FXmlNode& Node)
    {
        FVector CryPosition = FVector::ZeroVector;
        const bool bHasPosition = ParseVector3Csv(Node.GetAttribute(TEXT("Pos")), CryPosition);
        FVector CryAngles;
        FRotator Rotation = FRotator::ZeroRotator;
        if (ParseVector3Csv(Node.GetAttribute(TEXT("Angles")), CryAngles))
        {
            Rotation = bUseLegacyRotationFallback
                ? ConvertCryAnglesLegacy(CryAngles) : ConvertCryAnglesToUERotator(CryAngles);
        }

        FVector CryScale;
        const FVector Scale = ParseVector3Csv(Node.GetAttribute(TEXT("Scale")), CryScale)
            ? ConvertCryScaleToUE(CryScale) : FVector::OneVector;
        return {
            FTransform(Rotation, bHasPosition ? ConvertCryPositionToUE(CryPosition) : FVector::ZeroVector, Scale),
            bHasPosition
        };
    }

    class FGRPTransformResolver
    {
    public:
        explicit FGRPTransformResolver(const FXmlNode& Root)
        {
            IndexObjects(Root);
        }

        TOptional<FTransform> Resolve(const FXmlNode& Object)
        {
            return Resolve(Object, ReadGRPLocalPlacement(Object).Transform);
        }

        TOptional<FTransform> Resolve(const FXmlNode& Object, const FTransform& Local)
        {
            if (const FTransform* Cached = WorldTransforms.Find(&Object))
            {
                return *Cached;
            }

            if (ActiveObjects.Contains(&Object))
            {
                return {};
            }
            ActiveObjects.Add(&Object);
            ON_SCOPE_EXIT { ActiveObjects.Remove(&Object); };

            FTransform World;
            const FString ParentId = Object.GetAttribute(TEXT("Parent"));
            if (ParentId.IsEmpty())
            {
                World = FTransform(
                    GlobalYaw * Local.GetRotation(),
                    GlobalYaw.RotateVector(Local.GetLocation()) + FVector(GRPGlobalXYOffset.X, GRPGlobalXYOffset.Y, GRPGlobalZOffset),
                    Local.GetScale3D());
            }
            else
            {
                const FXmlNode* ParentNode = ObjectsById.FindRef(ParentId);
                if (!ParentNode)
                {
                    return {};
                }
                const TOptional<FTransform> Parent = Resolve(*ParentNode);
                if (!Parent.IsSet())
                {
                    return {};
                }
                World = FTransform(
                    Parent->GetRotation() * Local.GetRotation(),
                    Parent->TransformPosition(Local.GetLocation()),
                    Parent->GetScale3D() * Local.GetScale3D());
            }

            WorldTransforms.Add(&Object, World);
            return World;
        }

    private:
        void IndexObjects(const FXmlNode& Node)
        {
            if (Node.GetTag() == TEXT("Object"))
            {
                const FString Id = Node.GetAttribute(TEXT("Id"));
                if (!Id.IsEmpty())
                {
                    if (const FXmlNode** Existing = ObjectsById.Find(Id))
                    {
                        *Existing = nullptr; // Reject parent references to an ambiguous ID.
                    }
                    else
                    {
                        ObjectsById.Add(Id, &Node);
                    }
                }
            }
            for (const FXmlNode* Child : Node.GetChildrenNodes())
            {
                IndexObjects(*Child);
            }
        }

        const FQuat GlobalYaw{FVector::UpVector, FMath::DegreesToRadians(GlobalYawOffsetDeg)};
        TMap<FString, const FXmlNode*> ObjectsById;
        TMap<const FXmlNode*, FTransform> WorldTransforms;
        TSet<const FXmlNode*> ActiveObjects;
    };

    static TSharedPtr<FJsonObject> MakeVectorObject(const FVector& Vector)
    {
        TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
        Json->SetNumberField(TEXT("x"), Vector.X);
        Json->SetNumberField(TEXT("y"), Vector.Y);
        Json->SetNumberField(TEXT("z"), Vector.Z);
        return Json;
    }

    static TSharedPtr<FJsonObject> MakeRotatorObject(const FRotator& Rotator)
    {
        TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
        Json->SetNumberField(TEXT("pitch"), Rotator.Pitch);
        Json->SetNumberField(TEXT("yaw"), Rotator.Yaw);
        Json->SetNumberField(TEXT("roll"), Rotator.Roll);
        return Json;
    }

    static bool IsCryGeometryExtension(const FString& ExtensionWithDotLower)
    {
        return ExtensionWithDotLower == TEXT(".cgf")
            || ExtensionWithDotLower == TEXT(".cga")
            || ExtensionWithDotLower == TEXT(".bld");
    }

    static FString FindBlenderExecutable()
    {
        const FString EnvPath = FPlatformMisc::GetEnvironmentVariable(TEXT("BLENDER_EXE"));
        if (!EnvPath.IsEmpty())
        {
            if (FPaths::FileExists(EnvPath))
            {
                return EnvPath;
            }
        }

        const TArray<FString> Candidates = {
            TEXT("E:/GameDevLibrary/Programs/Portable/Blender_v5.0/blender.exe"),
            TEXT("C:/Program Files/Blender Foundation/Blender 5.0/blender.exe"),
            TEXT("C:/Program Files/Blender Foundation/Blender 4.4/blender.exe"),
            TEXT("C:/Program Files/Blender Foundation/Blender 4.3/blender.exe")
        };

        for (const FString& Candidate : Candidates)
        {
            if (FPaths::FileExists(Candidate))
            {
                return Candidate;
            }
        }

        return FString();
    }

    static FString FindCryAddonZip()
    {
        const FString EnvPath = FPlatformMisc::GetEnvironmentVariable(TEXT("CRYTOOLS_CGF_ADDON_ZIP"));
        if (!EnvPath.IsEmpty())
        {
            if (FPaths::FileExists(EnvPath))
            {
                return EnvPath;
            }
        }

        const TArray<FString> Candidates = {
            TEXT("C:/Users/codg2/Downloads/Compressed/CryTools_FC.zip")
        };

        for (const FString& Candidate : Candidates)
        {
            if (FPaths::FileExists(Candidate))
            {
                return Candidate;
            }
        }

        return FString();
    }

    static bool ConvertCryGeometryToFbxViaBlender(
        const FString& InFilePath,
        const FString& OutFbxPath,
        const FString& InGameRootPath,
        bool bSkipCollisionGeometry,
        FString& OutError)
    {
        OutError.Reset();

        const FString BlenderExe = FindBlenderExecutable();
        if (BlenderExe.IsEmpty())
        {
            OutError = TEXT("Blender executable not found. Set BLENDER_EXE env var or install Blender.");
            return false;
        }

        const FString AddonZip = FindCryAddonZip();
        if (AddonZip.IsEmpty())
        {
            OutError = TEXT("CryTools_FC.zip addon archive not found. Set CRYTOOLS_CGF_ADDON_ZIP env var.");
            return false;
        }

        const FString TempDir = FPaths::ProjectSavedDir() / TEXT("CryImporter");
        IFileManager::Get().MakeDirectory(*TempDir, true);
        const FString ScriptPath = TempDir / TEXT("blender_cgf_to_fbx.py");

        const FString Script = TEXT(
R"PY(import bpy
import os
import sys
import addon_utils

def _main():
    argv = sys.argv
    args = []
    if "--" in argv:
        args = argv[argv.index("--")+1:]
    if len(args) < 5:
        raise RuntimeError("Expected args: in_path out_path addon_zip game_root skip_collision")

    in_path = args[0]
    out_path = args[1]
    addon_zip = args[2]
    game_root = args[3]
    skip_collision = (args[4] == "1")

    bpy.ops.wm.read_factory_settings(use_empty=True)

    if addon_zip and os.path.exists(addon_zip):
        try:
            bpy.ops.preferences.addon_install(filepath=addon_zip, overwrite=False)
        except Exception:
            pass

    addon_utils.enable("io_import_cgf", default_set=True, persistent=False)

    kwargs = {
        "filepath": in_path,
        "import_materials": True,
        "import_normals": True,
        "import_uvs": True,
        "import_skeleton": True,
        "import_weights": True
    }
    if game_root:
        kwargs["game_root_override"] = game_root

    result = bpy.ops.import_scene.cgf(**kwargs)
    if "FINISHED" not in result:
        raise RuntimeError(f"import_scene.cgf failed: {result}")

    out_dir = os.path.dirname(out_path)
    if out_dir and not os.path.exists(out_dir):
        os.makedirs(out_dir, exist_ok=True)

    exp = bpy.ops.export_scene.fbx(
        filepath=out_path,
        use_selection=False,
        add_leaf_bones=False,
        bake_space_transform=False,
        apply_unit_scale=True
    )
    if "FINISHED" not in exp:
        raise RuntimeError(f"export_scene.fbx failed: {exp}")

if __name__ == "__main__":
    _main()
)PY");

        if (!FFileHelper::SaveStringToFile(Script, *ScriptPath))
        {
            OutError = TEXT("Failed to write temporary Blender conversion script.");
            return false;
        }

        const FString GameRootArg = InGameRootPath.IsEmpty() ? TEXT("") : InGameRootPath;
        const FString SkipArg = bSkipCollisionGeometry ? TEXT("1") : TEXT("0");

        const FString Args = FString::Printf(
            TEXT("-b --python \"%s\" -- \"%s\" \"%s\" \"%s\" \"%s\" \"%s\""),
            *ScriptPath,
            *InFilePath,
            *OutFbxPath,
            *AddonZip,
            *GameRootArg,
            *SkipArg);

        int32 ReturnCode = 0;
        FString StdOut;
        FString StdErr;
        FPlatformProcess::ExecProcess(*BlenderExe, *Args, &ReturnCode, &StdOut, &StdErr);

        if (ReturnCode != 0 || !FPaths::FileExists(OutFbxPath))
        {
            OutError = FString::Printf(
                TEXT("Blender CGF->FBX conversion failed (code %d). %s %s"),
                ReturnCode, *StdOut, *StdErr);
            return false;
        }

        return true;
    }

    static FString FindPythonExecutable()
    {
        const FString EnvPath = FPlatformMisc::GetEnvironmentVariable(TEXT("PYTHON_EXE"));
        if (!EnvPath.IsEmpty() && FPaths::FileExists(EnvPath))
        {
            return EnvPath;
        }

        const TArray<FString> Candidates = {
            TEXT("C:/Users/codg2/AppData/Local/Programs/Python/Python314/python.exe"),
            TEXT("C:/Users/codg2/AppData/Local/Python/pythoncore-3.14-64/python.exe")
        };

        for (const FString& Candidate : Candidates)
        {
            if (FPaths::FileExists(Candidate))
            {
                return Candidate;
            }
        }

        return FString();
    }

    static bool ConvertCryGeometryToObjViaPython(
        const FString& InFilePath,
        const FString& OutObjPath,
        FString& OutError)
    {
        OutError.Reset();

        const FString PythonExe = FindPythonExecutable();
        if (PythonExe.IsEmpty())
        {
            OutError = TEXT("Python executable not found. Set PYTHON_EXE env var.");
            return false;
        }

        const FString AddonZip = FindCryAddonZip();
        if (AddonZip.IsEmpty())
        {
            OutError = TEXT("CryTools_FC.zip addon archive not found. Set CRYTOOLS_CGF_ADDON_ZIP env var.");
            return false;
        }

        const FString TempDir = FPaths::ProjectSavedDir() / TEXT("CryImporter");
        IFileManager::Get().MakeDirectory(*TempDir, true);
        const FString ScriptPath = TempDir / TEXT("cgf_to_obj.py");

        const FString Script = TEXT(
R"PY(import os
import sys

def _main():
    args = sys.argv[1:]
    if len(args) < 3:
        raise RuntimeError("Expected args: in_path out_path addon_zip")

    in_path = args[0]
    out_path = args[1]
    addon_zip = args[2]

    sys.path.insert(0, addon_zip)
    from io_import_cgf import cry_chunk_reader

    archive = cry_chunk_reader.ChunkReader().read_file(in_path)
    mesh = None
    for m in archive.mesh_chunks:
        if m and m.vertices and m.faces:
            mesh = m
            break
    if mesh is None:
        raise RuntimeError("No mesh chunk with vertices/faces found in CGF file")

    out_dir = os.path.dirname(out_path)
    if out_dir and not os.path.exists(out_dir):
        os.makedirs(out_dir, exist_ok=True)

    with open(out_path, "w", encoding="utf-8") as f:
        f.write("# CGF converted by CryImporter python fallback\n")
        for v in mesh.vertices:
            x, y, z = v.pos
            f.write(f"v {x} {-y} {z}\n")
        for face in mesh.faces:
            a = int(face.v0) + 1
            b = int(face.v1) + 1
            c = int(face.v2) + 1
            f.write(f"f {a} {b} {c}\n")

if __name__ == "__main__":
    _main()
)PY");

        if (!FFileHelper::SaveStringToFile(Script, *ScriptPath))
        {
            OutError = TEXT("Failed to write temporary Python conversion script.");
            return false;
        }

        const FString Args = FString::Printf(
            TEXT("\"%s\" \"%s\" \"%s\" \"%s\""),
            *ScriptPath,
            *InFilePath,
            *OutObjPath,
            *AddonZip);

        int32 ReturnCode = 0;
        FString StdOut;
        FString StdErr;
        FPlatformProcess::ExecProcess(*PythonExe, *Args, &ReturnCode, &StdOut, &StdErr);

        if (ReturnCode != 0 || !FPaths::FileExists(OutObjPath))
        {
            OutError = FString::Printf(
                TEXT("Python CGF->OBJ conversion failed (code %d). %s %s"),
                ReturnCode, *StdOut, *StdErr);
            return false;
        }

        return true;
    }

    static UStaticMesh* DuplicateStaticMeshAsset(UStaticMesh* SourceMesh, const FString& TargetFolder, const FString& PreferredAssetName)
    {
        if (!SourceMesh)
        {
            return nullptr;
        }

        const FString SanitizedFolder = SanitizeImportSaveRootPath(TargetFolder);
        const FString SanitizedName = SanitizeAssetName(PreferredAssetName);
        const FString AssetPath = SanitizedFolder / SanitizedName;

        FAssetToolsModule& AssetToolsModule = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools"));
        FString UniquePackageName;
        FString UniqueAssetName;
        AssetToolsModule.Get().CreateUniqueAssetName(AssetPath, TEXT(""), UniquePackageName, UniqueAssetName);

        UPackage* Package = CreatePackage(*UniquePackageName);
        if (!Package)
        {
            return nullptr;
        }

        UStaticMesh* DuplicatedMesh = DuplicateObject<UStaticMesh>(SourceMesh, Package, *UniqueAssetName);
        if (!DuplicatedMesh)
        {
            return nullptr;
        }

        DuplicatedMesh->SetFlags(RF_Public | RF_Standalone);
        DuplicatedMesh->MarkPackageDirty();
        FAssetRegistryModule::AssetCreated(DuplicatedMesh);
        return DuplicatedMesh;
    }

    static int32 CreateAndAssignMaterialCopies(UStaticMesh* TargetMesh, const FString& TargetFolder)
    {
        if (!TargetMesh)
        {
            return 0;
        }

        const FString SanitizedFolder = SanitizeImportSaveRootPath(TargetFolder);
        const FString MeshName = SanitizeAssetName(TargetMesh->GetName());
        int32 CreatedCount = 0;

        const TArray<FStaticMaterial>& StaticMaterials = TargetMesh->GetStaticMaterials();
        for (int32 SlotIndex = 0; SlotIndex < StaticMaterials.Num(); ++SlotIndex)
        {
            UMaterialInterface* SourceMaterial = StaticMaterials[SlotIndex].MaterialInterface;
            if (!SourceMaterial)
            {
                continue;
            }

            const FString MaterialBaseName = FString::Printf(TEXT("%s_MI_%02d"), *MeshName, SlotIndex);
            const FString AssetPath = SanitizedFolder / SanitizeAssetName(MaterialBaseName);

            FAssetToolsModule& AssetToolsModule = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools"));
            FString UniquePackageName;
            FString UniqueAssetName;
            AssetToolsModule.Get().CreateUniqueAssetName(AssetPath, TEXT(""), UniquePackageName, UniqueAssetName);

            UPackage* Package = CreatePackage(*UniquePackageName);
            if (!Package)
            {
                continue;
            }

            UMaterialInstanceConstant* MaterialCopy = NewObject<UMaterialInstanceConstant>(Package, *UniqueAssetName, RF_Public | RF_Standalone);
            if (!MaterialCopy)
            {
                continue;
            }

            MaterialCopy->SetParentEditorOnly(SourceMaterial);
            MaterialCopy->MarkPackageDirty();
            FAssetRegistryModule::AssetCreated(MaterialCopy);
            TargetMesh->SetMaterial(SlotIndex, MaterialCopy);
            ++CreatedCount;
        }

        if (CreatedCount > 0)
        {
            TargetMesh->MarkPackageDirty();
        }

        return CreatedCount;
    }
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCryToolsGRPParentTransformTest, "CryTools.Import.GRP.ParentTransforms",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCryToolsGRPParentTransformTest::RunTest(const FString& Parameters)
{
    const FXmlFile Xml(
        TEXT("<Objects>")
        TEXT("<Object Type=\"Brush\" Id=\"child\" Parent=\"group\" Pos=\"1,2,3\" Scale=\"1,2,3\"/>")
        TEXT("<Object Type=\"Group\" Id=\"group\" Pos=\"100,200,30\" Scale=\"2,2,2\"/>")
        TEXT("<Object Type=\"Brush\" Id=\"at-pivot\" Parent=\"group\"/>")
        TEXT("<Object Type=\"Brush\" Id=\"lost\" Parent=\"missing\"/>")
        TEXT("<Object Type=\"Group\" Id=\"cycle-a\" Parent=\"cycle-b\"/>")
        TEXT("<Object Type=\"Group\" Id=\"cycle-b\" Parent=\"cycle-a\"/>")
        TEXT("</Objects>"),
        EConstructMethod::ConstructFromBuffer);
    if (!TestTrue(TEXT("The GRP fixture parses"), Xml.IsValid()))
    {
        return false;
    }

    const FXmlNode& Root = *Xml.GetRootNode();
    const TArray<FXmlNode*>& Objects = Root.GetChildrenNodes();
    CryImporter::FGRPTransformResolver Resolver(Root);
    const TOptional<FTransform> Child = Resolver.Resolve(*Objects[0]);
    const TOptional<FTransform> AtPivot = Resolver.Resolve(*Objects[2]);
    if (TestTrue(TEXT("A child resolves through a later group without a mesh"), Child.IsSet()))
    {
        TestTrue(TEXT("The group contributes its position and inherited scale"),
            Child->GetLocation().Equals(FVector(19014.0, 9634.0, -9248.0), 0.01));
        TestTrue(TEXT("The child retains its per-axis scale"),
            Child->GetScale3D().Equals(FVector(2.0, 4.0, 6.0), 0.001));
    }
    if (TestTrue(TEXT("A child without Pos resolves from its parent"), AtPivot.IsSet()))
    {
        TestTrue(TEXT("Omitted Pos places the child at the group pivot"),
            AtPivot->GetLocation().Equals(FVector(18614.0, 9434.0, -9848.0), 0.01));
    }
    TestFalse(TEXT("A missing parent is rejected"), Resolver.Resolve(*Objects[3]).IsSet());
    TestFalse(TEXT("A cyclic hierarchy is rejected"), Resolver.Resolve(*Objects[4]).IsSet());

    const FVector Point(18614.0, 9434.0, -9848.0);
    TestEqual(TEXT("Default calibration preserves the placement"),
        CryImporter::CalibratePlacementPosition(Point, FVector2D(1.0, 1.0), FVector2D::ZeroVector), Point);
    TestTrue(TEXT("Calibration changes only XY around the configured origin"),
        CryImporter::CalibratePlacementPosition(Point, FVector2D(0.5, 0.25), FVector2D(100.0, -500.0))
            .Equals(FVector(8714.0, 1434.0, -9848.0), 0.001));
    return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCryToolsLandscapePlacementTest, "CryTools.Import.GRP.LandscapePlacement",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCryToolsLandscapePlacementTest::RunTest(const FString& Parameters)
{
    UWorld* World = FAutomationEditorCommonUtils::CreateNewMap();
    if (!TestNotNull(TEXT("A test world is available"), World))
    {
        return false;
    }

    ALandscape* Landscape = World->SpawnActor<ALandscape>(FVector(-3150.0, -3150.0, 0.0), FRotator::ZeroRotator);
    if (!TestNotNull(TEXT("The test Landscape spawns"), Landscape))
    {
        return false;
    }
    Landscape->SetActorScale3D(FVector(100.0));
    TMap<FGuid, TArray<uint16>> HeightData;
    HeightData.Add(FGuid()).Init(32768, 64 * 64);
    TMap<FGuid, TArray<FLandscapeImportLayerInfo>> MaterialData;
    MaterialData.Add(FGuid());
    Landscape->Import(FGuid::NewGuid(), 0, 0, 63, 63, 1, 63, HeightData, nullptr,
        MaterialData, ELandscapeImportAlphamapType::Additive, TArrayView<const FLandscapeLayer>());
    Landscape->CreateLandscapeInfo();

    UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    if (!TestNotNull(TEXT("The built-in one-metre cube loads"), Cube))
    {
        return false;
    }
    const FString FixtureRoot = TEXT("/Game/CryToolsTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
    UPackage* Package = CreatePackage(*(FixtureRoot / TEXT("CryToolsFixtureCube")));
    UStaticMesh* FixtureMesh = DuplicateObject(Cube, Package, TEXT("CryToolsFixtureCube"));
    FAssetRegistryModule::AssetCreated(FixtureMesh);
    UPackage* GrassPackage = CreatePackage(*(FixtureRoot / TEXT("FixtureGrAsS")));
    UStaticMesh* GrassMesh = DuplicateObject(Cube, GrassPackage, TEXT("FixtureGrAsS"));
    FAssetRegistryModule::AssetCreated(GrassMesh);
    ON_SCOPE_EXIT
    {
        FAssetRegistryModule::AssetDeleted(FixtureMesh);
        FAssetRegistryModule::AssetDeleted(GrassMesh);
    };

    const FString FilePath = FPaths::CreateTempFilename(*FPaths::ProjectSavedDir(), TEXT("CryToolsFixture"), TEXT(".grp"));
    ON_SCOPE_EXIT { IFileManager::Get().Delete(*FilePath); };
    if (!TestTrue(TEXT("The synthetic GRP was written"), FFileHelper::SaveStringToFile(
        TEXT("<Objects>")
        TEXT("<Object Type=\"Group\" Id=\"group\" Pos=\"20,25,0\"/>")
        TEXT("<Object Type=\"Brush\" Prefab=\"CryToolsFixtureCube.cgf\" Parent=\"group\" Layer=\"Main\" Pos=\"-0.5,0,0\"/>")
        TEXT("<Object Type=\"Brush\" Prefab=\"CryToolsFixtureCube.cgf\" Parent=\"group\" Layer=\"Main\" Pos=\"0.5,0,0\"/>")
        TEXT("<Object Type=\"Brush\" Prefab=\"CryToolsFixtureCube.cgf\" Parent=\"group\" Layer=\"Interiors\" Pos=\"0,1.5,1\" Angles=\"0,0,30\" Scale=\"1,2,3\"/>")
        TEXT("<Object Type=\"Brush\" Prefab=\"CryToolsFixtureCube.cgf\" Pos=\"31,40,2\"/>")
        TEXT("</Objects>"), *FilePath)))
    {
        return false;
    }

    FCryImporterModule Importer;
    Importer.SetAssetSearchRootPath(FixtureRoot);
    Importer.CryTerrainSizeMeters = FVector2D(60.0);
    FText FitError;
    if (!TestTrue(TEXT("The 60 m source fits into the 63 m test Landscape"), Importer.FitPlacementToLandscape(Landscape, FitError)))
    {
        AddError(FitError.ToString());
        return false;
    }
    TestTrue(TEXT("Full-width fit would stretch the pivots by five percent"),
        Importer.PlacementScaleXY.Equals(FVector2D(1.05), 0.0001));
    Importer.ImportGRP(FilePath);

    TArray<AStaticMeshActor*> Actors;
    for (TActorIterator<AStaticMeshActor> It(World); It; ++It)
    {
        if (It->GetStaticMeshComponent()->GetStaticMesh() == FixtureMesh)
        {
            Actors.Add(*It);
        }
    }
    if (!TestEqual(TEXT("All four mesh actors were imported"), Actors.Num(), 4))
    {
        return false;
    }
    Actors.Sort([](const AStaticMeshActor& A, const AStaticMeshActor& B)
    {
        return A.GetActorLocation().Y < B.GetActorLocation().Y;
    });
    const AStaticMeshActor& First = *Actors[0];
    const AStaticMeshActor& Angled = *Actors[1];
    const AStaticMeshActor& Second = *Actors[2];
    TestTrue(TEXT("GRP children use their parent position and preserve relative spacing"),
        First.GetActorLocation().Equals(FVector(-500.0, -1050.0, -12848.0), 0.01) &&
        Second.GetActorLocation().Equals(FVector(-500.0, -950.0, -12848.0), 0.01));
    TestTrue(TEXT("The two cube faces meet without a gap"), FMath::IsNearlyEqual(
        First.GetComponentsBoundingBox().Max.Y, Second.GetComponentsBoundingBox().Min.Y, 0.05));
    TestTrue(TEXT("GRP meshes without Angles inherit the existing group yaw"),
        First.GetActorRotation().Equals(FRotator(0.0, 90.0, 0.0), 0.01));
    TestTrue(TEXT("The third mesh retains its original placement, yaw and per-axis scale"),
        Angled.GetActorLocation().Equals(FVector(-350.0, -1000.0, -12748.0), 0.01) &&
        Angled.GetActorRotation().Equals(FRotator(0.0, 60.0, 0.0), 0.01) &&
        Angled.GetActorScale3D().Equals(FVector(1.0, 2.0, 3.0), 0.01));

    TestEqual(TEXT("The first mesh goes into its GRP layer folder"), First.GetFolderPath(), FName(TEXT("Main")));
    TestEqual(TEXT("The second mesh shares its GRP layer folder"), Second.GetFolderPath(), FName(TEXT("Main")));
    TestEqual(TEXT("The angled mesh goes into its own GRP layer folder"), Angled.GetFolderPath(), FName(TEXT("Interiors")));
    TestEqual(TEXT("A mesh with no GRP layer goes into Other"), Actors[3]->GetFolderPath(), FName(TEXT("Other")));

    const FString VegPath = FPaths::ChangeExtension(FilePath, TEXT("veg"));
    ON_SCOPE_EXIT { IFileManager::Get().Delete(*VegPath); };
    if (!TestTrue(TEXT("The synthetic VEG was written"), FFileHelper::SaveStringToFile(
        TEXT("<Vegetation>")
        TEXT("<VegetationObject FileName=\"CryToolsFixtureCube.cgf\" Category=\"trees\">")
        TEXT("<Instances><Instance Pos=\"20,25,0\"/></Instances></VegetationObject>")
        TEXT("<VegetationObject FileName=\"FixtureGrAsS.cgf\" Category=\"bushes\">")
        TEXT("<Instances><Instance Pos=\"20,25,0\"/></Instances></VegetationObject>")
        TEXT("<VegetationObject FileName=\"CryToolsFixtureCube.cgf\" Category=\"underwater\">")
        TEXT("<Instances><Instance Pos=\"20,25,0\"/></Instances></VegetationObject>")
        TEXT("<VegetationObject FileName=\"CryToolsFixtureCube.cgf\">")
        TEXT("<Instances><Instance Pos=\"20,25,0\"/></Instances></VegetationObject>")
        TEXT("</Vegetation>"), *VegPath)))
    {
        return false;
    }

    Importer.ImportVEG(VegPath);
    TMap<FName, const UStaticMesh*> ExpectedFolders{
        {FName(TEXT("Vegetation/trees")), FixtureMesh},
        {FName(TEXT("Vegetation/bushes")), GrassMesh},
        {FName(TEXT("Vegetation/underwater")), FixtureMesh},
        {FName(TEXT("Vegetation")), FixtureMesh}
    };
    for (TActorIterator<AStaticMeshActor> It(World); It; ++It)
    {
        const UStaticMesh* Mesh = It->GetStaticMeshComponent()->GetStaticMesh();
        if ((Mesh == FixtureMesh || Mesh == GrassMesh) && !Actors.Contains(*It))
        {
            TestTrue(TEXT("VEG still uses the full Landscape fit"),
                It->GetActorLocation().Equals(FVector(-525.0, -1050.0, -12848.0), 0.01));
            const UStaticMesh* ExpectedMesh = nullptr;
            TestTrue(TEXT("The VEG actor is in the folder specified by its source category"),
                ExpectedFolders.RemoveAndCopyValue(It->GetFolderPath(), ExpectedMesh) && ExpectedMesh == Mesh);
        }
    }
    TestTrue(TEXT("All VEG category and uncategorized actors were imported"), ExpectedFolders.IsEmpty());

    UPackage* SkeletalPackage = CreatePackage(*(FixtureRoot / TEXT("Skeletal/CryToolsFixtureCube")));
    USkeletalMesh* FixtureSkeletalMesh = NewObject<USkeletalMesh>(SkeletalPackage, TEXT("CryToolsFixtureCube"), RF_Public | RF_Standalone);
    USkeleton* FixtureSkeleton = NewObject<USkeleton>(SkeletalPackage, TEXT("CryToolsFixtureSkeleton"));
    FReferenceSkeleton FixtureReference;
    {
        FReferenceSkeletonModifier Modifier(FixtureReference, FixtureSkeleton);
        Modifier.Add(FMeshBoneInfo(FName(TEXT("root")), TEXT("root"), INDEX_NONE), FTransform::Identity);
        Modifier.Add(FMeshBoneInfo(FName(TEXT("hinge")), TEXT("hinge"), 0), FTransform(FVector(10.0, 0.0, 0.0)));
    }
    FixtureSkeletalMesh->SetRefSkeleton(FixtureReference);
    FixtureSkeletalMesh->SetSkeleton(FixtureSkeleton);
    if (!TestTrue(TEXT("The fixture skeleton has a root and a hinge"), FixtureSkeleton->MergeAllBonesToBoneTree(FixtureSkeletalMesh, false)))
    {
        return false;
    }
    FAssetRegistryModule::AssetCreated(FixtureSkeletalMesh);
    ON_SCOPE_EXIT { FAssetRegistryModule::AssetDeleted(FixtureSkeletalMesh); };
    const FString CgaPath = FPaths::CreateTempFilename(*FPaths::ProjectSavedDir(), TEXT("CryToolsCGA"), TEXT(".grp"));
    ON_SCOPE_EXIT { IFileManager::Get().Delete(*CgaPath); };
    if (!TestTrue(TEXT("The mixed CGA fixture was written"), FFileHelper::SaveStringToFile(
        TEXT("<Objects>")
        TEXT("<Object Type=\"Entity\" Id=\"{01234567-89AB-CDEF-0123-456789ABCDEF}\" Layer=\"Animated\" Pos=\"31,40,2\" Angles=\"0,0,30\" Scale=\"1,2,3\">")
        TEXT("<Properties objModel=\"CryToolsFixtureCube.CGA\"/></Object>")
        TEXT("<Object Type=\"Brush\" Id=\"{FEDCBA98-7654-3210-FEDC-BA9876543210}\" Layer=\"Unposed\" Prefab=\"CryToolsFixtureCube.cga\" Pos=\"34,40,2\"/>")
        TEXT("<Object Type=\"Brush\" Layer=\"CgaFallback\" Prefab=\"FixtureGrAsS.cga\" Pos=\"31,40,0\"/>")
        TEXT("<Object Type=\"Brush\" Layer=\"Static\" Prefab=\"CryToolsFixtureCube.cgf\" Pos=\"31,40,0\"/>")
        TEXT("</Objects>"), *CgaPath)))
    {
        return false;
    }

    const FString PosePath = FPaths::ChangeExtension(CgaPath, TEXT("poses.xml"));
    ON_SCOPE_EXIT { IFileManager::Get().Delete(*PosePath); };
    if (!TestTrue(TEXT("A sidecar provides a pose for one instance by GUID"), FFileHelper::SaveStringToFile(
        TEXT("<CryToolsPoses Version=\"1\"><Object Id=\"01234567-89AB-CDEF-0123-456789ABCDEF\">")
        TEXT("<Bone Name=\"hinge\" RefX=\"1,0,0\" RefY=\"0,1,0\" RefZ=\"0,0,1\" RefPos=\"0.1,0,0\" ")
        TEXT("X=\"0,1,0\" Y=\"-1,0,0\" Z=\"0,0,1\" Pos=\"0.1,0,0\"/>")
        TEXT("</Object></CryToolsPoses>"), *PosePath)))
    {
        return false;
    }
    Importer.ImportSaveRootPath = FixtureRoot;
    Importer.ImportGRP(CgaPath);
    int32 SkeletalActors = 0;
    int32 PosedActors = 0;
    for (TActorIterator<ASkeletalMeshActor> It(World); It; ++It)
    {
        ++SkeletalActors;
        USkeletalMeshComponent* Component = It->GetSkeletalMeshComponent();
        if (It->GetFolderPath() == FName(TEXT("Unposed")))
        {
            TestTrue(TEXT("An instance of the same mesh with another GUID has no imported animation"),
                Component->GetSkeletalMeshAsset() == FixtureSkeletalMesh && Component->AnimationData.AnimToPlay == nullptr);
            continue;
        }
        ++PosedActors;
        TestTrue(TEXT("The CGA chooses the same-named Skeletal Mesh and retains the GRP transform and layer"),
            Component->GetSkeletalMeshAsset() == FixtureSkeletalMesh &&
            It->GetFolderPath() == FName(TEXT("Animated")) &&
            It->GetActorLocation().Equals(FVector(1000.0, 100.0, -12648.0), 0.01) &&
            It->GetActorRotation().Equals(FRotator(0.0, 60.0, 0.0), 0.01) &&
            It->GetActorScale3D().Equals(FVector(1.0, 2.0, 3.0), 0.01));
        const UAnimSequence* Pose = Cast<UAnimSequence>(Component->AnimationData.AnimToPlay.Get());
        if (TestNotNull(TEXT("The imported actor references a saved pose sequence"), Pose))
        {
            TArray<FTransform> Frames;
            Pose->GetDataModel()->GetBoneTrackTransforms(FName(TEXT("hinge")), Frames);
            TestTrue(TEXT("The hinge retains its translation and receives the captured mirrored rotation"),
                Frames.Num() == 2 && Frames[0].GetTranslation().Equals(FVector(10.0, 0.0, 0.0), 0.01) &&
                Frames[0].GetRotation().Rotator().Equals(FRotator(0.0, -90.0, 0.0), 0.01) &&
                Frames[0].Equals(Frames[1], 0.01));
            TestFalse(TEXT("The saved pose does not play or loop"), Component->AnimationData.bSavedLooping || Component->AnimationData.bSavedPlaying);
        }
    }
    int32 StaticMatches = 0;
    for (TActorIterator<AStaticMeshActor> It(World); It; ++It)
    {
        const UStaticMesh* Mesh = It->GetStaticMeshComponent()->GetStaticMesh();
        if ((It->GetFolderPath() == FName(TEXT("CgaFallback")) && Mesh == GrassMesh) ||
            (It->GetFolderPath() == FName(TEXT("Static")) && Mesh == FixtureMesh))
        {
            ++StaticMatches;
        }
    }
    TestEqual(TEXT("The matched CGA spawns two Skeletal Mesh actors"), SkeletalActors, 2);
    TestEqual(TEXT("Only the GUID with a snapshot receives a pose"), PosedActors, 1);
    TestEqual(TEXT("Unmatched CGA and CGF still spawn Static Mesh actors"), StaticMatches, 2);
    return true;
}
#endif

void FCryImporterModule::StartupModule()
{
    AssetSearchRootPath = CryImporter::SanitizeAssetSearchRootPath(AssetSearchRootPath);
    ImportSaveRootPath = CryImporter::SanitizeImportSaveRootPath(ImportSaveRootPath);

    FGlobalTabmanager::Get()->RegisterNomadTabSpawner(
        CryImporter::MainTabName,
        FOnSpawnTab::CreateRaw(this, &FCryImporterModule::OnSpawnPluginTab))
        .SetDisplayName(LOCTEXT("CryImporterTabTitle", "CryTools"))
        .SetMenuType(ETabSpawnerMenuType::Hidden);

    UToolMenus::RegisterStartupCallback(
        FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FCryImporterModule::RegisterMenus)
    );
}

void FCryImporterModule::ShutdownModule()
{
    UToolMenus::UnRegisterStartupCallback(this);
    UToolMenus::UnregisterOwner(this);

    FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(CryImporter::MainTabName);
}

void FCryImporterModule::RegisterMenus()
{
    FToolMenuOwnerScoped OwnerScoped(this);

    UToolMenu* Menu = UToolMenus::Get()->ExtendMenu("LevelEditor.MainMenu.Tools");
    FToolMenuSection& Section = Menu->AddSection(
        "CryImporter",
        LOCTEXT("CryImporterSection", "CryTools")
    );

    Section.AddMenuEntry(
        "OpenCryImporterPanel",
        LOCTEXT("CryImporterOpenPanelLabel", "Open CryTools"),
        LOCTEXT("CryImporterOpenPanelTooltip", "Open CryTools panel"),
        FSlateIcon(),
        FUIAction(FExecuteAction::CreateRaw(this, &FCryImporterModule::OpenPluginWindow))
    );
}

void FCryImporterModule::OpenPluginWindow()
{
    FGlobalTabmanager::Get()->TryInvokeTab(CryImporter::MainTabName);
}

void FCryImporterModule::OpenImportDialog()
{
    ImportButtonClicked();
}

void FCryImporterModule::OpenImportVEGDialog()
{
    ImportVEGButtonClicked();
}

void FCryImporterModule::OpenImportGeometryDialog()
{
    ImportGeometryButtonClicked();
}

void FCryImporterModule::OpenImportAnimationDialog()
{
    ImportAnimationButtonClicked();
}

void FCryImporterModule::OpenExportDialog()
{
    ExportSelectedGroup();
}

FString FCryImporterModule::GetAssetSearchRootPath() const
{
    return AssetSearchRootPath;
}

void FCryImporterModule::SetAssetSearchRootPath(const FString& InPath)
{
    AssetSearchRootPath = CryImporter::SanitizeAssetSearchRootPath(InPath);
}

FReply FCryImporterModule::HandleImportButtonClicked()
{
    ImportButtonClicked();
    return FReply::Handled();
}

FReply FCryImporterModule::HandleExportButtonClicked()
{
    ExportSelectedGroup();
    return FReply::Handled();
}

FReply FCryImporterModule::HandleImportVEGButtonClicked()
{
    ImportVEGButtonClicked();
    return FReply::Handled();
}

FReply FCryImporterModule::HandleImportGeometryButtonClicked()
{
    ImportGeometryButtonClicked();
    return FReply::Handled();
}

FReply FCryImporterModule::HandleImportAnimationButtonClicked()
{
    ImportAnimationButtonClicked();
    return FReply::Handled();
}

FReply FCryImporterModule::HandleResetAssetSearchPathClicked()
{
    AssetSearchRootPath = TEXT("/Game/Objects");
    return FReply::Handled();
}

FReply FCryImporterModule::HandleFitPlacementToLandscapeClicked()
{
    FText Error;
    if (!FitPlacementToLandscape(CryImporter::FindSelectedLandscape(), Error))
    {
        FMessageDialog::Open(EAppMsgType::Ok, Error);
    }
    return FReply::Handled();
}

bool FCryImporterModule::FitPlacementToLandscape(ALandscape* Landscape, FText& OutError)
{
    if (!FMath::IsFinite(CryTerrainSizeMeters.X) || !FMath::IsFinite(CryTerrainSizeMeters.Y) ||
        CryTerrainSizeMeters.X <= 0.0 || CryTerrainSizeMeters.Y <= 0.0)
    {
        OutError = LOCTEXT("PlacementFitNeedsSourceSize", "Enter both original CryEngine terrain dimensions in metres.");
        return false;
    }

    const ULandscapeInfo* Info = Landscape ? Landscape->GetLandscapeInfo() : nullptr;
    FIntRect Extent;
    if (!Info || !Info->GetLandscapeExtent(Extent) || Extent.Width() <= 0 || Extent.Height() <= 0 ||
        (Landscape->GetWorld()->IsPartitionedWorld() && Info->GetCompleteLandscapeExtent() != Extent))
    {
        OutError = LOCTEXT("PlacementFitNeedsLandscape", "Select one fully loaded Landscape.");
        return false;
    }

    const FTransform TerrainToWorld = Landscape->LandscapeActorToWorld();
    const FVector TerrainScale = TerrainToWorld.GetScale3D();
    if (!TerrainToWorld.GetRotation().IsIdentity() || TerrainScale.X <= 0.0 || TerrainScale.Y <= 0.0)
    {
        OutError = LOCTEXT("PlacementFitNeedsAlignedLandscape",
            "Automatic fitting requires an unrotated Landscape with positive X and Y scale.");
        return false;
    }

    const FVector OriginWorld = TerrainToWorld.TransformPosition(FVector(Extent.Min.X, Extent.Min.Y, 0.0));

    // The existing mirror and yaw map Cry Y to Unreal X, and Cry X to Unreal Y.
    PlacementScaleXY.X = (Extent.Width() * TerrainScale.X) / (CryTerrainSizeMeters.Y * 100.0);
    PlacementScaleXY.Y = (Extent.Height() * TerrainScale.Y) / (CryTerrainSizeMeters.X * 100.0);
    PlacementOffsetXY = FVector2D(
        OriginWorld.X - CryImporter::GlobalPlacementOffset.X,
        OriginWorld.Y - CryImporter::GlobalPlacementOffset.Y);
    PlacementCalibrationWorld = Landscape->GetWorld();
    PlacementLandscape = Landscape;
    UE_LOG(LogTemp, Display, TEXT("CryImporter: Landscape fit '%s': source size %s m; origin (%.2f, %.2f) cm; target size (%.2f, %.2f) m; XY scale %s."),
        *Landscape->GetPathName(), *CryTerrainSizeMeters.ToString(), OriginWorld.X, OriginWorld.Y,
        Extent.Width() * TerrainScale.X / 100.0, Extent.Height() * TerrainScale.Y / 100.0, *PlacementScaleXY.ToString());
    return true;
}

FReply FCryImporterModule::HandleResetPlacementCalibrationClicked()
{
    PlacementScaleXY = FVector2D(1.0, 1.0);
    PlacementOffsetXY = FVector2D::ZeroVector;
    PlacementCalibrationWorld.Reset();
    PlacementLandscape.Reset();
    return FReply::Handled();
}

void FCryImporterModule::SetManualPlacementValue(double& Value, double NewValue)
{
    UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (PlacementCalibrationWorld.Get() != World)
    {
        HandleResetPlacementCalibrationClicked();
    }
    Value = NewValue;
    PlacementCalibrationWorld = World;
    PlacementLandscape.Reset();
}

FText FCryImporterModule::GetPlacementCalibrationStatus() const
{
    const UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
    if (World && PlacementCalibrationWorld.Get() == World)
    {
        if (const ALandscape* Landscape = PlacementLandscape.Get())
        {
            return FText::Format(LOCTEXT("PlacementFittedStatus", "Fit on import: {0}"),
                FText::FromString(Landscape->GetActorLabel()));
        }
        return LOCTEXT("PlacementManualStatus", "Manual placement is active for this level.");
    }
    return LOCTEXT("PlacementUncalibratedStatus", "No placement calibration for this level.");
}

bool FCryImporterModule::PreparePlacementImport(UWorld& World)
{
    if (PlacementCalibrationWorld.Get() != &World || PlacementLandscape.IsStale())
    {
        HandleResetPlacementCalibrationClicked();
    }

    ALandscape* Landscape = PlacementLandscape.Get();
    if (!Landscape && !PlacementCalibrationWorld.IsValid() && CryTerrainSizeMeters.X > 0.0 && CryTerrainSizeMeters.Y > 0.0)
    {
        Landscape = CryImporter::FindSelectedLandscape();
    }
    if (Landscape)
    {
        FText Error;
        if (!FitPlacementToLandscape(Landscape, Error))
        {
            FMessageDialog::Open(EAppMsgType::Ok, Error);
            return false;
        }
    }
    else if (!PlacementCalibrationWorld.IsValid() && TActorIterator<ALandscape>(&World))
    {
        if (FMessageDialog::Open(EAppMsgType::YesNo, EAppReturnType::No, LOCTEXT("ConfirmLegacyPlacement",
            "This level has a Landscape but placement is not calibrated. To align the import, choose No, select the Landscape, and set the original CryEngine terrain size under Placement Calibration. Import using the legacy offsets anyway?")) != EAppReturnType::Yes)
        {
            return false;
        }
    }
    UE_LOG(LogTemp, Display, TEXT("CryImporter: Importing into '%s' with %s XY placement; scale %s, extra offset %s cm."),
        *World.GetPathName(), Landscape ? TEXT("Landscape-fitted") : (PlacementCalibrationWorld.IsValid() ? TEXT("manual") : TEXT("legacy")),
        *PlacementScaleXY.ToString(), *PlacementOffsetXY.ToString());
    return true;
}

FReply FCryImporterModule::HandleResetGameTexturesRootPathClicked()
{
    GameTexturesRootPath = TEXT("");
    return FReply::Handled();
}

FReply FCryImporterModule::HandleResetImportSaveRootPathClicked()
{
    ImportSaveRootPath = TEXT("/Game/CryImported");
    return FReply::Handled();
}

FReply FCryImporterModule::HandleLandscapeSmoothClicked()
{
    if (!ApplyLandscapeSmooth(LandscapeSmoothStrength))
    {
        const FText ReasonText = LastLandscapeSmoothError.IsEmpty()
            ? LOCTEXT("LandscapeSmoothFailedReasonFallback", "Landscape Auto Smooth failed.")
            : FText::FromString(LastLandscapeSmoothError);
        FMessageDialog::Open(EAppMsgType::Ok, ReasonText);
    }
    return FReply::Handled();
}

FReply FCryImporterModule::HandleConvertSelectionToFoliageClicked()
{
    if (!ConvertSelectedStaticMeshesToFoliage())
    {
        FMessageDialog::Open(EAppMsgType::Ok, FoliageConversionError);
    }
    return FReply::Handled();
}

FReply FCryImporterModule::HandleConvertFoliageToActorsClicked()
{
    if (!ConvertSelectedFoliageToStaticMeshes())
    {
        FMessageDialog::Open(
            EAppMsgType::Ok,
            LOCTEXT("ConvertFoliageToActorsFailed", "Select static-mesh instances using Select or Lasso in Foliage Mode on an unlocked level."));
    }
    return FReply::Handled();
}

FReply FCryImporterModule::HandleSnapSelectionToLandscapeClicked()
{
    if (!SnapSelectedActorsToLandscape())
    {
        FMessageDialog::Open(
            EAppMsgType::Ok,
            LOCTEXT("SnapSelectionToLandscapeFailed", "Snap to landscape failed. Select one or more StaticMesh actors and make sure a Landscape is present under them."));
    }
    return FReply::Handled();
}

void FCryImporterModule::OnAssetSearchPathCommitted(const FText& InText, ETextCommit::Type CommitType)
{
    SetAssetSearchRootPath(InText.ToString());
}

void FCryImporterModule::OnGameTexturesRootPathCommitted(const FText& InText, ETextCommit::Type CommitType)
{
    (void)CommitType;
    GameTexturesRootPath = InText.ToString().TrimStartAndEnd();
    GameTexturesRootPath.ReplaceInline(TEXT("\\"), TEXT("/"));
}

void FCryImporterModule::OnImportSaveRootPathCommitted(const FText& InText, ETextCommit::Type CommitType)
{
    (void)CommitType;
    ImportSaveRootPath = CryImporter::SanitizeImportSaveRootPath(InText.ToString());
}

void FCryImporterModule::OnSkipCollisionLikeGeometryChanged(ECheckBoxState InState)
{
    bSkipCollisionLikeGeometry = (InState == ECheckBoxState::Checked);
}

void FCryImporterModule::OnImportPhysicsMaterialMetadataChanged(ECheckBoxState InState)
{
    bImportPhysicsMaterialMetadata = (InState == ECheckBoxState::Checked);
}

void FCryImporterModule::OnCreateMeshAssetCopiesChanged(ECheckBoxState InState)
{
    bCreateMeshAssetCopies = (InState == ECheckBoxState::Checked);
}

void FCryImporterModule::OnCreateMaterialAssetsChanged(ECheckBoxState InState)
{
    bCreateMaterialAssets = (InState == ECheckBoxState::Checked);
}

void FCryImporterModule::OnCreateTextureAssetsChanged(ECheckBoxState InState)
{
    bCreateTextureAssets = (InState == ECheckBoxState::Checked);
}

void FCryImporterModule::OnUseLandscapeCenterOriginChanged(ECheckBoxState InState)
{
    bUseLandscapeCenterOrigin = (InState == ECheckBoxState::Checked);
}

void FCryImporterModule::OnLandscapeSmoothPreserveMeanChanged(ECheckBoxState InState)
{
    bLandscapeSmoothPreserveMean = (InState == ECheckBoxState::Checked);
}

void FCryImporterModule::OnLandscapeSmoothBilateralChanged(ECheckBoxState InState)
{
    bLandscapeSmoothUseBilateral = (InState == ECheckBoxState::Checked);
}

void FCryImporterModule::OnLandscapeSmoothRangeSigmaCommitted(const FText& InText, ETextCommit::Type CommitType)
{
    (void)CommitType;
    float Parsed = 0.0f;
    if (CryImporter::TryParseFloat(InText.ToString(), Parsed))
    {
        LandscapeSmoothRangeSigma = FMath::Clamp(Parsed, 1.0f, 8192.0f);
    }
}

ECheckBoxState FCryImporterModule::GetSkipCollisionLikeGeometryState() const
{
    return bSkipCollisionLikeGeometry ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

ECheckBoxState FCryImporterModule::GetImportPhysicsMaterialMetadataState() const
{
    return bImportPhysicsMaterialMetadata ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

ECheckBoxState FCryImporterModule::GetCreateMeshAssetCopiesState() const
{
    return bCreateMeshAssetCopies ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

ECheckBoxState FCryImporterModule::GetCreateMaterialAssetsState() const
{
    return bCreateMaterialAssets ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

ECheckBoxState FCryImporterModule::GetCreateTextureAssetsState() const
{
    return bCreateTextureAssets ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

ECheckBoxState FCryImporterModule::GetUseLandscapeCenterOriginState() const
{
    return bUseLandscapeCenterOrigin ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

ECheckBoxState FCryImporterModule::GetLandscapeSmoothPreserveMeanState() const
{
    return bLandscapeSmoothPreserveMean ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}

ECheckBoxState FCryImporterModule::GetLandscapeSmoothBilateralState() const
{
    return bLandscapeSmoothUseBilateral ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
}
void FCryImporterModule::ImportButtonClicked()
{
    IDesktopPlatform* DesktopPlatform = FDesktopPlatformModule::Get();
    if (!DesktopPlatform)
    {
        return;
    }

    TArray<FString> OutFiles;
    const bool bOpened = DesktopPlatform->OpenFileDialog(
        nullptr,
        TEXT("Select GRP file"),
        FPaths::ProjectDir(),
        TEXT(""),
        TEXT("GRP Files (*.grp)|*.grp"),
        EFileDialogFlags::None,
        OutFiles
    );

    if (!bOpened || OutFiles.Num() == 0)
    {
        return;
    }

    ImportGRP(OutFiles[0]);
}

void FCryImporterModule::ImportVEGButtonClicked()
{
    IDesktopPlatform* DesktopPlatform = FDesktopPlatformModule::Get();
    if (!DesktopPlatform)
    {
        return;
    }

    TArray<FString> OutFiles;
    const bool bOpened = DesktopPlatform->OpenFileDialog(
        nullptr,
        TEXT("Select VEG file"),
        FPaths::ProjectDir(),
        TEXT(""),
        TEXT("VEG Files (*.veg)|*.veg"),
        EFileDialogFlags::None,
        OutFiles
    );

    if (!bOpened || OutFiles.Num() == 0)
    {
        return;
    }

    ImportVEG(OutFiles[0]);
}

void FCryImporterModule::ImportGeometryButtonClicked()
{
    IDesktopPlatform* DesktopPlatform = FDesktopPlatformModule::Get();
    if (!DesktopPlatform)
    {
        return;
    }

    TArray<FString> OutFiles;
    const bool bOpened = DesktopPlatform->OpenFileDialog(
        nullptr,
        TEXT("Select Cry Geometry file"),
        FPaths::ProjectDir(),
        TEXT(""),
        TEXT("Cry Geometry Files (*.cgf;*.cga;*.bld)|*.cgf;*.cga;*.bld"),
        EFileDialogFlags::None,
        OutFiles
    );

    if (!bOpened || OutFiles.Num() == 0)
    {
        return;
    }

    LastGeometryImportError.Reset();
    int32 ImportedCount = 0;
    for (const FString& FilePath : OutFiles)
    {
        ImportedCount += ImportCryGeometryFile(FilePath) ? 1 : 0;
    }

    UE_LOG(LogTemp, Display, TEXT("CryImporter: Geometry import completed. Imported %d file(s) out of %d."), ImportedCount, OutFiles.Num());
    if (ImportedCount == 0)
    {
        const FText ReasonText = LastGeometryImportError.IsEmpty()
            ? LOCTEXT("GeometryImportFailedReasonFallback", "See Output Log for detailed import errors.")
            : FText::FromString(LastGeometryImportError);
        FMessageDialog::Open(
            EAppMsgType::Ok,
            FText::Format(
                LOCTEXT("GeometryImportFailed", "No geometry files were imported.\n\nReason: {0}"),
                ReasonText));
    }
}

void FCryImporterModule::ImportAnimationButtonClicked()
{
    IDesktopPlatform* DesktopPlatform = FDesktopPlatformModule::Get();
    if (!DesktopPlatform)
    {
        return;
    }

    TArray<FString> OutFiles;
    const bool bOpened = DesktopPlatform->OpenFileDialog(
        nullptr,
        TEXT("Select Cry Animation file"),
        FPaths::ProjectDir(),
        TEXT(""),
        TEXT("Cry Animation Files (*.caf;*.anm;*.cal)|*.caf;*.anm;*.cal"),
        EFileDialogFlags::None,
        OutFiles
    );

    if (!bOpened || OutFiles.Num() == 0)
    {
        return;
    }

    for (const FString& FilePath : OutFiles)
    {
        ImportCryAnimationFile(FilePath);
    }
}

bool FCryImporterModule::ImportCryGeometryFile(const FString& FilePath)
{
    UWorld* World = GEditor ? GEditor->GetEditorSubsystem<UUnrealEditorSubsystem>()->GetEditorWorld() : nullptr;
    if (!World)
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: No editor world available."));
        LastGeometryImportError = TEXT("No editor world available.");
        return false;
    }

    const FString PrefabPath = CryImporter::ExtractCryPrefabPathFromDiskPath(FilePath, GameTexturesRootPath);
    if (PrefabPath.IsEmpty())
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: Failed to derive prefab path from '%s'."), *FilePath);
        LastGeometryImportError = TEXT("Failed to derive prefab path from source file.");
        return false;
    }

    if (bSkipCollisionLikeGeometry && CryImporter::IsCollisionLikeMarker(PrefabPath))
    {
        UE_LOG(LogTemp, Display, TEXT("CryImporter: Skipped collision-like geometry '%s'."), *PrefabPath);
        LastGeometryImportError = TEXT("Geometry was skipped by collision/no-draw filter.");
        return false;
    }

    const FString SaveRoot = CryImporter::SanitizeImportSaveRootPath(ImportSaveRootPath);
    ImportSaveRootPath = SaveRoot;
    const FString MeshFolder = SaveRoot / TEXT("Meshes");
    const FString MeshAssetName = CryImporter::SanitizeAssetName(FPaths::GetBaseFilename(PrefabPath));

    if (!bCreateMeshAssetCopies)
    {
        UE_LOG(LogTemp, Display, TEXT("CryImporter: 'Create imported mesh assets' disabled, but direct geometry import requires mesh asset creation. Proceeding with import."));
    }

    FAssetToolsModule& AssetToolsModule = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools"));
    auto ImportAsStaticMesh = [&AssetToolsModule, &MeshFolder, &MeshAssetName](const FString& InSourceFile, bool bReplaceExisting) -> UStaticMesh*
    {
        UAssetImportTask* ImportTask = NewObject<UAssetImportTask>();
        ImportTask->Filename = InSourceFile;
        ImportTask->DestinationPath = MeshFolder;
        ImportTask->DestinationName = MeshAssetName;
        ImportTask->bAutomated = true;
        ImportTask->bReplaceExisting = bReplaceExisting;
        ImportTask->bSave = true;

        TArray<UAssetImportTask*> Tasks;
        Tasks.Add(ImportTask);
        AssetToolsModule.Get().ImportAssetTasks(Tasks);

        for (const FString& ObjectPath : ImportTask->ImportedObjectPaths)
        {
            if (UObject* ImportedObject = StaticLoadObject(UObject::StaticClass(), nullptr, *ObjectPath))
            {
                if (UStaticMesh* ImportedMesh = Cast<UStaticMesh>(ImportedObject))
                {
                    return ImportedMesh;
                }
            }
        }

        return nullptr;
    };

    UStaticMesh* MeshToUse = ImportAsStaticMesh(FilePath, false);

    if (!MeshToUse)
    {
        const FString Extension = FPaths::GetExtension(FilePath, true).ToLower();
        if (CryImporter::IsCryGeometryExtension(Extension))
        {
            const FString TempDir = FPaths::ProjectSavedDir() / TEXT("CryImporter") / TEXT("Converted");
            IFileManager::Get().MakeDirectory(*TempDir, true);
            const FString ConvertedObjPath = TempDir / (FPaths::GetBaseFilename(FilePath) + TEXT("_") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".obj"));

            FString ConvertError;
            if (CryImporter::ConvertCryGeometryToObjViaPython(
                FilePath,
                ConvertedObjPath,
                ConvertError))
            {
                UE_LOG(LogTemp, Display, TEXT("CryImporter: Python converted '%s' -> '%s'."), *FilePath, *ConvertedObjPath);
                MeshToUse = ImportAsStaticMesh(ConvertedObjPath, true);
            }
            else
            {
                UE_LOG(LogTemp, Warning, TEXT("CryImporter: Python fallback conversion failed for '%s': %s"), *FilePath, *ConvertError);
                LastGeometryImportError = FString::Printf(
                    TEXT("CGF import failed and Python fallback failed. %s"),
                    *ConvertError);
                return false;
            }
        }

        if (!MeshToUse)
        {
            UE_LOG(LogTemp, Warning,
                TEXT("CryImporter: Geometry file '%s' was not imported as UStaticMesh. This usually means no Unreal importer/factory is registered for this format."),
                *FilePath);
            LastGeometryImportError = FString::Printf(
                TEXT("Unreal did not import '%s' as StaticMesh. Most likely there is no factory/importer for .cgf/.cga/.bld."),
                *FPaths::GetCleanFilename(FilePath));
            return false;
        }
    }

    if (bCreateMaterialAssets)
    {
        const FString MaterialsFolder = SaveRoot / TEXT("Materials");
        const int32 CreatedMaterials = CryImporter::CreateAndAssignMaterialCopies(MeshToUse, MaterialsFolder);
        UE_LOG(LogTemp, Display, TEXT("CryImporter: Created %d material asset(s) for '%s'."), CreatedMaterials, *MeshToUse->GetPathName());

        if (bCreateTextureAssets)
        {
            UE_LOG(LogTemp, Warning,
                TEXT("CryImporter: Texture asset creation is marked experimental and is not fully implemented yet for '%s'."),
                *FilePath);
        }
    }

    const FScopedTransaction Transaction(LOCTEXT("CryImportGeometryTransaction", "Import Cry Geometry"));
    World->Modify();

    AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>(FVector::ZeroVector, FRotator::ZeroRotator);
    if (!Actor)
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: Failed to spawn actor for '%s'."), *FilePath);
        LastGeometryImportError = TEXT("StaticMesh was imported but actor spawn failed.");
        return false;
    }

    Actor->SetFlags(RF_Transactional);
    Actor->Modify();
    if (UStaticMeshComponent* MeshComp = Actor->GetStaticMeshComponent())
    {
        MeshComp->SetStaticMesh(MeshToUse);
    }

    Actor->SetActorLabel(FPaths::GetBaseFilename(PrefabPath));
    CryImporter::AddTagIfMissing(Actor, FString::Printf(TEXT("CrySource:%s"), *FPaths::GetCleanFilename(FilePath)));
    if (bImportPhysicsMaterialMetadata)
    {
        CryImporter::AddTagIfMissing(Actor, TEXT("CryPhysMat:from_source"));
    }

    UE_LOG(LogTemp, Display, TEXT("CryImporter: Imported geometry '%s' using mesh '%s'."), *FilePath, *MeshToUse->GetPathName());
    return true;
}

void FCryImporterModule::ImportCryAnimationFile(const FString& FilePath)
{
    const FString Extension = FPaths::GetExtension(FilePath, true).ToLower();
    if (Extension == TEXT(".cal"))
    {
        FString CalText;
        if (!FFileHelper::LoadFileToString(CalText, *FilePath))
        {
            UE_LOG(LogTemp, Warning, TEXT("CryImporter: Failed to read CAL '%s'."), *FilePath);
            return;
        }

        TArray<FString> Lines;
        CalText.ParseIntoArrayLines(Lines, true);
        int32 AnimationRefs = 0;
        for (FString Line : Lines)
        {
            Line = Line.TrimStartAndEnd();
            if (!Line.IsEmpty() && !Line.StartsWith(TEXT("#")))
            {
                ++AnimationRefs;
            }
        }

        UE_LOG(LogTemp, Display, TEXT("CryImporter: Parsed CAL '%s' with %d animation reference line(s)."), *FilePath, AnimationRefs);
        return;
    }

    TArray<uint8> Binary;
    if (!FFileHelper::LoadFileToArray(Binary, *FilePath))
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: Failed to read animation file '%s'."), *FilePath);
        return;
    }

    if (Binary.Num() < 16)
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: Animation file '%s' is too small or invalid."), *FilePath);
        return;
    }

    UE_LOG(LogTemp, Display, TEXT("CryImporter: Read animation file '%s' (%d bytes). Full UE animation import pipeline is pending implementation."),
        *FilePath, Binary.Num());
}

bool FCryImporterModule::ApplyLandscapeSmooth(float SmoothStrength)
{
    LastLandscapeSmoothError.Reset();
    if (!GEditor || GEditor->PlayWorld)
    {
        LastLandscapeSmoothError = TEXT("Landscape smoothing is available in the editor outside Play In Editor.");
        return false;
    }

    ALandscape* Landscape = CryImporter::FindSelectedLandscape();
    ULandscapeInfo* LandscapeInfo = Landscape ? Landscape->GetLandscapeInfo() : nullptr;
    if (!IsValid(LandscapeInfo))
    {
        LastLandscapeSmoothError = TEXT("Select a single Landscape with loaded components.");
        return false;
    }

    if (FLevelUtils::IsLevelLocked(Landscape->GetLevel()))
    {
        LastLandscapeSmoothError = TEXT("Unlock the Landscape's level before smoothing it.");
        return false;
    }

    FIntRect Extent;
    if (!LandscapeInfo->GetLandscapeExtent(Extent) || Extent.Width() <= 0 || Extent.Height() <= 0)
    {
        LastLandscapeSmoothError = TEXT("Failed to get the loaded Landscape extent.");
        return false;
    }

    if (Landscape->GetWorld()->IsPartitionedWorld() && LandscapeInfo->GetCompleteLandscapeExtent() != Extent)
    {
        LastLandscapeSmoothError = TEXT("Load the entire Landscape in World Partition before smoothing.");
        return false;
    }

    const int32 ComponentSize = LandscapeInfo->ComponentSizeQuads;
    if (ComponentSize <= 0 || Extent.Width() % ComponentSize != 0 || Extent.Height() % ComponentSize != 0 ||
        static_cast<int64>(Extent.Width() / ComponentSize) * (Extent.Height() / ComponentSize) != LandscapeInfo->XYtoComponentMap.Num())
    {
        LastLandscapeSmoothError = TEXT("Smoothing requires a fully loaded rectangular Landscape with no missing components.");
        return false;
    }

    for (const auto& Entry : LandscapeInfo->XYtoComponentMap)
    {
        ULandscapeComponent* Component = Entry.Value;
        ALandscapeProxy* Proxy = IsValid(Component) ? Component->GetLandscapeProxy() : nullptr;
        if (!IsValid(Proxy) || !Component->GetHeightmap() || FLevelUtils::IsLevelLocked(Proxy->GetLevel()))
        {
            LastLandscapeSmoothError = TEXT("All Landscape components must have heightmaps and be in unlocked levels.");
            return false;
        }
    }

    const int32 MinX = Extent.Min.X;
    const int32 MinY = Extent.Min.Y;
    const int32 MaxX = Extent.Max.X;
    const int32 MaxY = Extent.Max.Y;
    const int32 Width = Extent.Width() + 1;
    const int32 Height = Extent.Height() + 1;
    const int64 NumSamples64 = static_cast<int64>(Width) * static_cast<int64>(Height);
    if (NumSamples64 <= 0 || NumSamples64 > TNumericLimits<int32>::Max())
    {
        LastLandscapeSmoothError = TEXT("Landscape extent is too large.");
        return false;
    }
    const int32 NumSamples = static_cast<int32>(NumSamples64);

    const float Strength = FMath::Clamp(SmoothStrength, 0.0f, 1.0f);
    if (Strength <= KINDA_SMALL_NUMBER)
    {
        return true;
    }

#if UE_VERSION_OLDER_THAN(5, 7, 0)
    const bool bUseEditLayer = Landscape->CanHaveLayersContent();
#else
    constexpr bool bUseEditLayer = true;
#endif
    if (bUseEditLayer && !Landscape->IsUpToDate())
    {
        FScopedSlowTask UpdateProgress(1.0f, LOCTEXT("RefreshBeforeSmoothing", "Updating Landscape Edit Layers"));
        UpdateProgress.MakeDialogDelayed(0.5f);
        UpdateProgress.EnterProgressFrame();
        Landscape->ForceUpdateLayersContent();
        if (!Landscape->IsUpToDate())
        {
            Landscape->ForceLayersFullUpdate();
        }
        if (!Landscape->IsUpToDate())
        {
            LastLandscapeSmoothError = TEXT("Unreal could not finish updating this Landscape. Check that all of its components are loaded and use the desktop rendering preview.");
            return false;
        }
    }

    const int32 KernelRadius = FMath::Clamp(LandscapeSmoothRadius, 1, 12);
    const int32 KernelDiameter = 2 * KernelRadius + 1;
    const float RangeSigma = FMath::Max(1.0f, LandscapeSmoothRangeSigma);
    const float TwoRangeSigmaSqInv = 1.0f / (2.0f * RangeSigma * RangeSigma);
    const float SpatialSigma = FMath::Max(1.0f, static_cast<float>(KernelRadius) * 0.75f);
    const float TwoSpatialSigmaSqInv = 1.0f / (2.0f * SpatialSigma * SpatialSigma);

    TArray<double> RangeWeights;
    TArray<double> SpatialWeights;
    if (bLandscapeSmoothUseBilateral)
    {
        RangeWeights.SetNumUninitialized(static_cast<int32>(LandscapeDataAccess::MaxValue) + 1);
        for (int32 Index = 0; Index < RangeWeights.Num(); ++Index)
        {
            const double Difference = Index;
            RangeWeights[Index] = FMath::Exp(-Difference * Difference * TwoRangeSigmaSqInv);
        }
        SpatialWeights.SetNumUninitialized(KernelDiameter * KernelDiameter);
        for (int32 Y = -KernelRadius; Y <= KernelRadius; ++Y)
        {
            for (int32 X = -KernelRadius; X <= KernelRadius; ++X)
            {
                SpatialWeights[(Y + KernelRadius) * KernelDiameter + X + KernelRadius] =
                    FMath::Exp(-static_cast<double>(X * X + Y * Y) * TwoSpatialSigmaSqInv);
            }
        }
    }

    TArray<uint16> SourceData;
    SourceData.Init(static_cast<uint16>(LandscapeDataAccess::MidValue), NumSamples);
    {
        // An explicit invalid GUID reads the composed heightmap even when Sculpt has an active layer.
        FLandscapeEditDataInterface ComposedHeightmap(LandscapeInfo, FGuid());
        ComposedHeightmap.GetHeightDataFast(MinX, MinY, MaxX, MaxY, SourceData.GetData(), 0);
    }

    TArray<uint16> SmoothedData;
    SmoothedData.SetNumUninitialized(NumSamples);

    int64 SumBefore = 0;
    for (uint16 V : SourceData)
    {
        SumBefore += static_cast<int64>(V);
    }

    FScopedSlowTask Progress(static_cast<float>(Height), LOCTEXT("LandscapeSmoothingProgress", "Smoothing Landscape"));
    Progress.MakeDialogDelayed(0.5f, true);
    for (int32 Y = MinY; Y <= MaxY; ++Y)
    {
        Progress.EnterProgressFrame();
        if (Progress.ShouldCancel())
        {
            return true;
        }

        const int32 SampleYMin = FMath::Max(MinY, Y - KernelRadius);
        const int32 SampleYMax = FMath::Min(MaxY, Y + KernelRadius);

        for (int32 X = MinX; X <= MaxX; ++X)
        {
            const int32 SampleXMin = FMath::Max(MinX, X - KernelRadius);
            const int32 SampleXMax = FMath::Min(MaxX, X + KernelRadius);

            int64 Sum = 0;
            int32 Count = 0;
            double WeightedSum = 0.0;
            double WeightTotal = 0.0;

            const int32 CenterIndex = (Y - MinY) * Width + (X - MinX);
            const int32 CenterH = SourceData[CenterIndex];

            for (int32 SampleY = SampleYMin; SampleY <= SampleYMax; ++SampleY)
            {
                const int32 RowOffset = (SampleY - MinY) * Width;
                for (int32 SampleX = SampleXMin; SampleX <= SampleXMax; ++SampleX)
                {
                    const uint16 SampleH16 = SourceData[RowOffset + (SampleX - MinX)];
                    Sum += static_cast<int64>(SampleH16);
                    ++Count;

                    if (bLandscapeSmoothUseBilateral)
                    {
                        const int32 Difference = FMath::Abs(static_cast<int32>(SampleH16) - CenterH);
                        const int32 WeightIndex = (SampleY - Y + KernelRadius) * KernelDiameter + SampleX - X + KernelRadius;
                        const double W = RangeWeights[Difference] * SpatialWeights[WeightIndex];
                        WeightTotal += W;
                        WeightedSum += W * static_cast<double>(SampleH16);
                    }
                }
            }

            const int32 Index = CenterIndex;
            const float Current = static_cast<float>(SourceData[Index]);
            float Average = static_cast<float>(Sum) / static_cast<float>(Count);

            if (bLandscapeSmoothUseBilateral && WeightTotal > 1e-6)
            {
                Average = static_cast<float>(WeightedSum / WeightTotal);
            }

            const int32 Blended = FMath::RoundToInt(FMath::Lerp(Current, Average, Strength));
            SmoothedData[Index] = static_cast<uint16>(FMath::Clamp(Blended, 0, static_cast<int32>(LandscapeDataAccess::MaxValue)));
        }
    }

    if (bLandscapeSmoothPreserveMean)
    {
        int64 SumAfter = 0;
        for (uint16 V : SmoothedData)
        {
            SumAfter += static_cast<int64>(V);
        }

        const double MeanBefore = static_cast<double>(SumBefore) / static_cast<double>(NumSamples);
        const double MeanAfter = static_cast<double>(SumAfter) / static_cast<double>(NumSamples);
        const int32 Offset = FMath::RoundToInt(static_cast<float>(MeanBefore - MeanAfter));

        if (Offset != 0)
        {
            for (int32 Idx = 0; Idx < SmoothedData.Num(); ++Idx)
            {
                const int32 Adjusted = static_cast<int32>(SmoothedData[Idx]) + Offset;
                SmoothedData[Idx] = static_cast<uint16>(FMath::Clamp(Adjusted, 0, static_cast<int32>(LandscapeDataAccess::MaxValue)));
            }
        }
    }

    int32 ChangedSamples = 0;
    int32 MaxSampleDelta = 0;
    for (int32 Index = 0; Index < NumSamples; ++Index)
    {
        const int32 Delta = FMath::Abs(static_cast<int32>(SmoothedData[Index]) - SourceData[Index]);
        ChangedSamples += Delta != 0;
        MaxSampleDelta = FMath::Max(MaxSampleDelta, Delta);
    }
    if (ChangedSamples == 0)
    {
        UE_LOG(LogTemp, Display, TEXT("CryImporter: Landscape smooth '%s': no heights changed at strength %.2f and radius %d."),
            *Landscape->GetPathName(), Strength, KernelRadius);
        return true;
    }

    FGuid TargetLayer;
    if (bUseEditLayer)
    {
        bool bCanReuseTopLayer = false;
#if UE_VERSION_OLDER_THAN(5, 6, 0)
        const int32 TopLayerIndex = Landscape->GetLayerCount() - 1;
        if (const FLandscapeLayer* TopLayer = Landscape->GetLayerConst(TopLayerIndex);
            TopLayer && CryImporter::IsLandscapeSmoothingLayer(TopLayer->Name))
        {
            TargetLayer = TopLayer->Guid;
            bCanReuseTopLayer = TopLayer->bVisible && !TopLayer->bLocked &&
                TopLayer->BlendMode == ELandscapeBlendMode::LSBM_AdditiveBlend && TopLayer->HeightmapAlpha == 1.0f;
        }
#else
        const TArray<const ULandscapeEditLayerBase*> Layers = Landscape->GetEditLayersConst();
        const int32 TopLayerIndex = Layers.Num() - 1;
        if (const ULandscapeEditLayerBase* TopLayer = Layers.IsEmpty() ? nullptr : Layers.Last();
            TopLayer && CryImporter::IsLandscapeSmoothingLayer(TopLayer->GetName()))
        {
            TargetLayer = TopLayer->GetGuid();
            bCanReuseTopLayer = TopLayer->IsVisible() && !TopLayer->IsLocked() &&
                TopLayer->GetBlendMode() == ELandscapeBlendMode::LSBM_AdditiveBlend &&
                TopLayer->GetAlphaForTargetType(ELandscapeToolTargetType::Heightmap) == 1.0f;
        }
#endif
        TArray<uint16> PreviousLayerHeights;
        if (TargetLayer.IsValid())
        {
            if (!bCanReuseTopLayer || !Landscape->GetBrushesForLayer(TopLayerIndex).IsEmpty())
            {
                LastLandscapeSmoothError = TEXT("The top CryTools Smooth layer must be visible, unlocked, additive, and have height alpha 1 with no brushes.");
                return false;
            }
            if (!CryImporter::HasSeparateLayerHeightmaps(*LandscapeInfo, TargetLayer))
            {
                LastLandscapeSmoothError = TEXT("Could not access the existing smoothing layer's heightmaps.");
                return false;
            }
            PreviousLayerHeights.SetNumUninitialized(NumSamples);
            FLandscapeEditDataInterface LayerHeightmap(LandscapeInfo, TargetLayer);
            LayerHeightmap.GetHeightDataFast(MinX, MinY, MaxX, MaxY, PreviousLayerHeights.GetData(), 0);
        }
        else if (Landscape->IsMaxLayersReached())
        {
            LastLandscapeSmoothError = TEXT("Move an existing CryTools Smooth layer to the top of the stack, or free one slot to add it.");
            return false;
        }

        constexpr int32 NeutralHeight = static_cast<int32>(LandscapeDataAccess::MidValue);
        for (int32 Index = 0; Index < NumSamples; ++Index)
        {
            // The composite already includes the previous pass, so store only the additional correction.
            const int32 PreviousHeight = PreviousLayerHeights.IsEmpty() ? NeutralHeight : PreviousLayerHeights[Index];
            const int32 DeltaHeight = PreviousHeight + static_cast<int32>(SmoothedData[Index]) - SourceData[Index];
            if (DeltaHeight < 0 || DeltaHeight > static_cast<int32>(LandscapeDataAccess::MaxValue))
            {
                LastLandscapeSmoothError = TEXT("Smoothing exceeds the range of an additive Edit Layer. Try a lower strength.");
                return false;
            }
            SmoothedData[Index] = static_cast<uint16>(DeltaHeight);
        }

    }

    FScopedTransaction Transaction(LOCTEXT("CryImporterLandscapeAutoSmooth", "CryTools Smooth Landscape"));
    const bool bReuseLayer = TargetLayer.IsValid();
    if (bUseEditLayer && !bReuseLayer)
    {
        const int32 LayerIndex = Landscape->CreateLayer(CryImporter::LandscapeSmoothingLayerName);
        if (LayerIndex == INDEX_NONE)
        {
            LastLandscapeSmoothError = TEXT("Could not create a smoothing Edit Layer.");
            Transaction.Cancel();
            return false;
        }

#if UE_VERSION_OLDER_THAN(5, 6, 0)
        if (const FLandscapeLayer* Layer = Landscape->GetLayerConst(LayerIndex))
        {
            TargetLayer = Layer->Guid;
        }
#else
        if (const ULandscapeEditLayerBase* Layer = Landscape->GetEditLayerConst(LayerIndex))
        {
            TargetLayer = Layer->GetGuid();
        }
#endif
        // GetHeightmap can return the combined heightmap if the requested layer has no texture.
        if (!CryImporter::HasSeparateLayerHeightmaps(*LandscapeInfo, TargetLayer))
        {
            Landscape->DeleteLayer(LayerIndex);
            LastLandscapeSmoothError = TEXT("Could not access the smoothing Edit Layer.");
            Transaction.Cancel();
            return false;
        }
    }

    Landscape->Modify();
    LandscapeInfo->Modify();
    {
        FScopedSetLandscapeEditingLayer EditLayer(Landscape, TargetLayer);
        FHeightmapAccessor<false> HeightAccessor(LandscapeInfo);
        HeightAccessor.SetData(MinX, MinY, MaxX, MaxY, SmoothedData.GetData());
        HeightAccessor.Flush();
    }
    if (bUseEditLayer)
    {
        Landscape->RequestLayersContentUpdateForceAll(ELandscapeLayerUpdateMode::Update_Heightmap_All, true);
        Landscape->ForceUpdateLayersContent();
    }
    const double MaxHeightDeltaCm = MaxSampleDelta * LANDSCAPE_ZSCALE * FMath::Abs(Landscape->GetActorScale3D().Z);
    UE_LOG(LogTemp, Display, TEXT("CryImporter: Landscape smooth '%s': %d/%d heights changed, max %.2f cm; strength %.2f, radius %d (%s)."),
        *Landscape->GetPathName(), ChangedSamples, NumSamples, MaxHeightDeltaCm, Strength, KernelRadius,
        bReuseLayer ? TEXT("reused Edit Layer") : (bUseEditLayer ? TEXT("new Edit Layer") : TEXT("direct heightmap")));

    return true;
}

bool FCryImporterModule::SnapSelectedActorsToLandscape()
{
    if (!GEditor)
    {
        return false;
    }

    UWorld* World = GEditor->GetEditorSubsystem<UUnrealEditorSubsystem>()->GetEditorWorld();
    if (!World)
    {
        return false;
    }

    USelection* Selection = GEditor->GetSelectedActors();
    if (!Selection || Selection->Num() == 0)
    {
        return false;
    }

    const double TraceHalf = 10000000.0;
    int32 SnappedCount = 0;
    TArray<AActor*> SelectedActors;
    SelectedActors.Reserve(Selection->Num());
    for (FSelectionIterator It(*Selection); It; ++It)
    {
        if (AActor* SelectedActor = Cast<AActor>(*It))
        {
            SelectedActors.Add(SelectedActor);
        }
    }

    const FScopedTransaction Transaction(LOCTEXT("CryImporterSnapToLandscapeTx", "CryImporter Snap To Landscape"));
    World->Modify();

    auto FindLandscapeHit = [](const TArray<FHitResult>& Hits, FHitResult& OutLandscapeHit) -> bool
    {
        for (const FHitResult& CandidateHit : Hits)
        {
            if (CandidateHit.GetActor() && CandidateHit.GetActor()->IsA<ALandscapeProxy>())
            {
                OutLandscapeHit = CandidateHit;
                return true;
            }
        }
        return false;
    };

    for (AActor* Actor : SelectedActors)
    {
        if (!Actor)
        {
            continue;
        }

        UStaticMeshComponent* MeshComp = nullptr;
        if (AStaticMeshActor* StaticMeshActor = Cast<AStaticMeshActor>(Actor))
        {
            MeshComp = StaticMeshActor->GetStaticMeshComponent();
        }
        else
        {
            MeshComp = Actor->FindComponentByClass<UStaticMeshComponent>();
        }

        if (!MeshComp || !MeshComp->GetStaticMesh())
        {
            continue;
        }

        const FVector Loc = Actor->GetActorLocation();
        const FVector Start(Loc.X, Loc.Y, Loc.Z + TraceHalf);
        const FVector End(Loc.X, Loc.Y, Loc.Z - TraceHalf);

        FCollisionQueryParams Params(SCENE_QUERY_STAT(CryImporterSnapToLandscape), false);
        for (AActor* IgnoredActor : SelectedActors)
        {
            if (IgnoredActor)
            {
                Params.AddIgnoredActor(IgnoredActor);
            }
        }

        TArray<FHitResult> Hits;
        FHitResult LandscapeHit;
        bool bHitLandscape = false;

        if (World->LineTraceMultiByChannel(Hits, Start, End, ECC_WorldStatic, Params))
        {
            bHitLandscape = FindLandscapeHit(Hits, LandscapeHit);
        }

        if (!bHitLandscape)
        {
            Hits.Reset();
            if (World->LineTraceMultiByChannel(Hits, Start, End, ECC_Visibility, Params))
            {
                bHitLandscape = FindLandscapeHit(Hits, LandscapeHit);
            }
        }

        if (!bHitLandscape || !LandscapeHit.bBlockingHit)
        {
            continue;
        }

        Actor->Modify();
        Actor->SetActorLocation(FVector(Loc.X, Loc.Y, LandscapeHit.Location.Z));
        ++SnappedCount;
    }

    UE_LOG(LogTemp, Display, TEXT("CryImporter: Snapped %d actor(s) to landscape."), SnappedCount);
    return SnappedCount > 0;
}

void FCryImporterModule::ExportSelectedGroup()
{
    IDesktopPlatform* DesktopPlatform = FDesktopPlatformModule::Get();
    if (!DesktopPlatform)
    {
        return;
    }

    FString DefaultPath = FPaths::ProjectSavedDir();
    FString DefaultFile = TEXT("UE_GroupExport.json");

    TArray<FString> OutFiles;
    const bool bSaved = DesktopPlatform->SaveFileDialog(
        nullptr,
        TEXT("Export Selected Group"),
        DefaultPath,
        DefaultFile,
        TEXT("JSON Files (*.json)|*.json"),
        EFileDialogFlags::None,
        OutFiles
    );

    if (!bSaved || OutFiles.Num() == 0)
    {
        return;
    }

    if (!ExportActorsToJson(OutFiles[0]))
    {
        FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("ExportFailedMessage", "Export failed. Check Output Log for details."));
    }
}

bool FCryImporterModule::ExportActorsToJson(const FString& FilePath)
{
    if (!GEditor)
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: GEditor is not available for export."));
        return false;
    }

    USelection* Selection = GEditor->GetSelectedActors();
    if (!Selection || Selection->Num() == 0)
    {
        FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("NoSelectionMessage", "Select one or more actors to export."));
        return false;
    }

    TArray<TSharedPtr<FJsonValue>> ActorArray;

    for (FSelectionIterator It(*Selection); It; ++It)
    {
        AActor* Actor = Cast<AActor>(*It);
        if (!Actor)
        {
            continue;
        }

        TSharedPtr<FJsonObject> ActorJson = MakeShared<FJsonObject>();
        ActorJson->SetStringField(TEXT("actor_label"), Actor->GetActorLabel());
        ActorJson->SetStringField(TEXT("actor_name"), Actor->GetName());
        ActorJson->SetStringField(TEXT("actor_class"), Actor->GetClass()->GetPathName());
        ActorJson->SetObjectField(TEXT("location"), CryImporter::MakeVectorObject(Actor->GetActorLocation()));
        ActorJson->SetObjectField(TEXT("rotation"), CryImporter::MakeRotatorObject(Actor->GetActorRotation()));
        ActorJson->SetObjectField(TEXT("scale"), CryImporter::MakeVectorObject(Actor->GetActorScale3D()));

        if (const AStaticMeshActor* StaticMeshActor = Cast<AStaticMeshActor>(Actor))
        {
            if (const UStaticMeshComponent* MeshComp = StaticMeshActor->GetStaticMeshComponent())
            {
                if (const UStaticMesh* Mesh = MeshComp->GetStaticMesh())
                {
                    ActorJson->SetStringField(TEXT("static_mesh"), Mesh->GetPathName());
                }
            }
        }

        ActorArray.Add(MakeShared<FJsonValueObject>(ActorJson));
    }

    TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
    Root->SetStringField(TEXT("format"), TEXT("CryImporterExport"));
    Root->SetStringField(TEXT("version"), TEXT("1.0"));
    Root->SetStringField(TEXT("exported_at"), FDateTime::Now().ToIso8601());
    Root->SetNumberField(TEXT("actor_count"), ActorArray.Num());
    Root->SetArrayField(TEXT("actors"), ActorArray);

    FString Output;
    const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Output);
    if (!FJsonSerializer::Serialize(Root.ToSharedRef(), Writer))
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: Failed to serialize export JSON."));
        return false;
    }

    if (!FFileHelper::SaveStringToFile(Output, *FilePath))
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: Failed to write export file '%s'."), *FilePath);
        return false;
    }

    UE_LOG(LogTemp, Display, TEXT("CryImporter: Exported %d actor(s) to '%s'."), ActorArray.Num(), *FilePath);
    return true;
}

void FCryImporterModule::ImportGRP(const FString& FilePath)
{
    FString XmlContent;
    if (!FFileHelper::LoadFileToString(XmlContent, *FilePath))
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: Failed to read GRP '%s'."), *FilePath);
        return;
    }

    FXmlFile XmlFile(XmlContent, EConstructMethod::ConstructFromBuffer);
    if (!XmlFile.IsValid())
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: Invalid XML in GRP '%s'."), *FilePath);
        return;
    }

    FXmlNode* RootNode = XmlFile.GetRootNode();
    if (!RootNode)
    {
        return;
    }

    UWorld* World = GEditor ? GEditor->GetEditorSubsystem<UUnrealEditorSubsystem>()->GetEditorWorld() : nullptr;
    if (!World)
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: No editor world available."));
        return;
    }

    if (!PreparePlacementImport(*World))
    {
        return;
    }

    const FScopedTransaction Transaction(LOCTEXT("CryImportTransaction", "Import CryEngine GRP"));
    World->Modify();

    TMap<FString, UStaticMesh*> MeshByPathKey;
    TMultiMap<FString, UStaticMesh*> MeshByShortName;
    TMap<FString, const FAssetData*> SkeletalByPathKey;
    TMultiMap<FString, const FAssetData*> SkeletalByShortName;
    TMap<FString, FVector> LastKnownLocationByLayer;
    CryImporter::FGRPTransformResolver TransformResolver(*RootNode);
    const FQuat GlobalYawQuat(FVector::UpVector, FMath::DegreesToRadians(CryImporter::GlobalYawOffsetDeg));
    FVector2D GRPScale = PlacementScaleXY;
    FVector2D GRPOffset = PlacementOffsetXY;
    if (PlacementLandscape.IsValid())
    {
        // Center the original footprint. Stretching the pivots opens gaps in modular geometry.
        const FVector2D SourceHalfSpan(CryTerrainSizeMeters.Y * 50.0, CryTerrainSizeMeters.X * 50.0);
        GRPOffset += SourceHalfSpan * (PlacementScaleXY - FVector2D(1.0));
        GRPScale = FVector2D(1.0);
    }
    UE_LOG(LogTemp, Display, TEXT("CryImporter: GRP position scale %s, extra offset %s cm."),
        *GRPScale.ToString(), *GRPOffset.ToString());
    int32 DebugLoggedTransforms = 0;
    int32 DebugLoggedUnresolved = 0;
    int32 ObjectModelPathCount = 0;
    int32 EntityModelPathCount = 0;
    int32 EntityPrototypeLibraryPathCount = 0;
    int32 EntityWithoutModelPathCount = 0;
    int32 ResolvedMeshCount = 0;
    int32 UnresolvedMeshCount = 0;
    int32 SpawnedActorCount = 0;
    int32 AppliedPoseCount = 0;
    const CryImporter::FGRPPoseSnapshots PoseSnapshots = CryImporter::ReadGRPPoseSnapshots(FilePath);
    const CryImporter::FEntityPrototypeModelMaps EntityPrototypeModelMaps =
        CryImporter::LoadEntityPrototypeModelMaps(FilePath);

    FAssetRegistryModule& AssetRegistryModule =
        FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry");

    FARFilter Filter;
    const FString SearchRoot = CryImporter::SanitizeAssetSearchRootPath(AssetSearchRootPath);
    AssetSearchRootPath = SearchRoot;
    Filter.PackagePaths.Add(FName(*SearchRoot));
    Filter.ClassPaths.Add(UStaticMesh::StaticClass()->GetClassPathName());
    const FTopLevelAssetPath SkeletalClassPath = USkeletalMesh::StaticClass()->GetClassPathName();
    Filter.ClassPaths.Add(SkeletalClassPath);
    Filter.bRecursivePaths = true;

    TArray<FAssetData> AssetList;
    AssetRegistryModule.Get().GetAssets(Filter, AssetList);

    for (const FAssetData& Asset : AssetList)
    {
        if (Asset.AssetClassPath == SkeletalClassPath)
        {
            CryImporter::IndexMeshAsset(Asset, &Asset, SkeletalByPathKey, SkeletalByShortName);
        }
        else if (UStaticMesh* Mesh = Cast<UStaticMesh>(Asset.GetAsset()))
        {
            CryImporter::IndexMeshAsset(Asset, Mesh, MeshByPathKey, MeshByShortName);
        }
    }

    TFunction<void(FXmlNode*)> ParseNode;
    ParseNode = [&](FXmlNode* Node)
    {
        if (!Node)
        {
            return;
        }

        if (Node->GetTag() == TEXT("Object"))
        {
            const FString TypeString = Node->GetAttribute(TEXT("Type"));
            const bool bEntityLike = TypeString.Contains(TEXT("Entity"));
            const FString ObjectName = Node->GetAttribute(TEXT("Name"));
            const FString PrototypeId = CryImporter::NormalizePrototypeId(Node->GetAttribute(TEXT("Prototype")));
            FString PrefabPath = Node->GetAttribute(TEXT("Prefab"));
            if (PrefabPath.IsEmpty())
            {
                PrefabPath = CryImporter::ExtractEntityModelPath(Node);
                if (!PrefabPath.IsEmpty())
                {
                    ++EntityModelPathCount;
                }
                else if (bEntityLike)
                {
                    if (!PrototypeId.IsEmpty())
                    {
                        if (const FString* FoundByPrototypeId = EntityPrototypeModelMaps.ModelByPrototypeId.Find(PrototypeId))
                        {
                            PrefabPath = *FoundByPrototypeId;
                        }
                    }

                    if (PrefabPath.IsEmpty() && !ObjectName.IsEmpty())
                    {
                        const FString PrototypeNameKey = CryImporter::NormalizeNameKey(CryImporter::StripEntityInstanceNumber(ObjectName));
                        if (const FString* FoundByPrototypeName = EntityPrototypeModelMaps.ModelByName.Find(PrototypeNameKey))
                        {
                            PrefabPath = *FoundByPrototypeName;
                        }
                    }

                    if (!PrefabPath.IsEmpty())
                    {
                        ++EntityPrototypeLibraryPathCount;
                    }
                }
                if (PrefabPath.IsEmpty() && bEntityLike)
                {
                    ++EntityWithoutModelPathCount;
                }
            }
            const FString MaterialString = Node->GetAttribute(TEXT("Material"));
            const FString LayerName = Node->GetAttribute(TEXT("Layer"));
            const FString ObjectId = Node->GetAttribute(TEXT("Id"));
            const FString ParentId = Node->GetAttribute(TEXT("Parent"));

            if (!PrefabPath.IsEmpty())
            {
                ++ObjectModelPathCount;
                if (bSkipCollisionLikeGeometry
                    && (CryImporter::IsCollisionLikeMarker(PrefabPath) || CryImporter::IsCollisionLikeMarker(MaterialString)))
                {
                    return;
                }

                USkeletalMesh* SkeletalMesh = nullptr;
                const bool bCga = PrefabPath.EndsWith(TEXT(".cga"), ESearchCase::IgnoreCase);
                if (bCga)
                {
                    const FAssetData* SkeletalAsset = nullptr;
                    if (CryImporter::TryResolveMeshByCryPath(PrefabPath, SkeletalByPathKey, SkeletalByShortName, SkeletalAsset))
                    {
                        SkeletalMesh = Cast<USkeletalMesh>(SkeletalAsset->GetAsset());
                    }
                }

                UStaticMesh* SelectedMesh = nullptr;
                if (!SkeletalMesh)
                {
                    CryImporter::TryResolveMeshByCryPath(PrefabPath, MeshByPathKey, MeshByShortName, SelectedMesh);
                }

                if (SkeletalMesh || SelectedMesh)
                {
                    ++ResolvedMeshCount;
                    const CryImporter::FGRPLocalPlacement Local = CryImporter::ReadGRPLocalPlacement(*Node);
                    FTransform WorldPlacement;
                    if (Local.bHasPosition || !ParentId.IsEmpty())
                    {
                        const TOptional<FTransform> Resolved = TransformResolver.Resolve(*Node, Local.Transform);
                        if (!Resolved.IsSet())
                        {
                            UE_LOG(LogTemp, Warning,
                                TEXT("CryImporter: Object '%s' has an unresolved GRP parent '%s'. Skipping object."),
                                *ObjectName, *ParentId);
                            return;
                        }
                        WorldPlacement = *Resolved;
                    }
                    else
                    {
                        const FVector* Fallback = LastKnownLocationByLayer.Find(LayerName);
                        if (LayerName.IsEmpty() || !Fallback)
                        {
                            UE_LOG(LogTemp, Warning,
                                TEXT("CryImporter: Object '%s' has no Pos or Parent and no previous location for layer '%s'. Skipping object."),
                                *ObjectName, *LayerName);
                            return;
                        }

                        WorldPlacement = FTransform(
                            GlobalYawQuat * Local.Transform.GetRotation(), *Fallback, Local.Transform.GetScale3D());
                        UE_LOG(LogTemp, Warning,
                            TEXT("CryImporter: Object '%s' has no Pos. Using last known location from layer '%s'."),
                            *ObjectName, *LayerName);
                    }

                    const FVector Location = CryImporter::CalibratePlacementPosition(
                        WorldPlacement.GetLocation(), GRPScale, GRPOffset);
                    const FVector LocalPosition = Local.Transform.GetLocation();
                    const FRotator Rotation = WorldPlacement.GetRotation().Rotator().GetNormalized();
                    const FVector Scale3D = WorldPlacement.GetScale3D();
                    if (DebugLoggedTransforms < 8)
                    {
                        UE_LOG(LogTemp, Display,
                            TEXT("CryImporter: GRP final '%s' id='%s' parent='%s' localPos=(%.3f, %.3f, %.3f) worldPos=(%.3f, %.3f, %.3f) worldRot=(P%.3f Y%.3f R%.3f) worldScale=(%.3f, %.3f, %.3f)"),
                            *FPaths::GetBaseFilename(PrefabPath),
                            *ObjectId,
                            *ParentId,
                            LocalPosition.X, LocalPosition.Y, LocalPosition.Z,
                            Location.X, Location.Y, Location.Z,
                            Rotation.Pitch, Rotation.Yaw, Rotation.Roll,
                            Scale3D.X, Scale3D.Y, Scale3D.Z);
                        ++DebugLoggedTransforms;
                    }

                    UClass* ActorClass = SkeletalMesh ? ASkeletalMeshActor::StaticClass() : AStaticMeshActor::StaticClass();
                    AActor* Actor = World->SpawnActor<AActor>(ActorClass, Location, Rotation);
                    if (Actor)
                    {
                        ++SpawnedActorCount;
                        Actor->SetFlags(RF_Transactional);
                        Actor->Modify();

                        if (SkeletalMesh)
                        {
                            USkeletalMeshComponent* Component = CastChecked<ASkeletalMeshActor>(Actor)->GetSkeletalMeshComponent();
                            Component->SetSkeletalMeshAsset(SkeletalMesh);
                            FGuid Id;
                            if (!PoseSnapshots.IsEmpty() && FGuid::Parse(ObjectId, Id))
                            {
                                if (const CryImporter::FCrySkeletonPose* Pose = PoseSnapshots.Find(Id))
                                {
                                    if (UAnimSequence* Sequence = CryImporter::CreateGRPPoseSequence(*SkeletalMesh, *Pose, Id,
                                        CryImporter::SanitizeImportSaveRootPath(ImportSaveRootPath)))
                                    {
                                        Component->Modify();
                                        Component->OverrideAnimationData(Sequence, false, false);
                                        ++AppliedPoseCount;
                                    }
                                }
                            }
                        }
                        else
                        {
                            CastChecked<AStaticMeshActor>(Actor)->GetStaticMeshComponent()->SetStaticMesh(SelectedMesh);
                        }

                        Actor->SetActorScale3D(Scale3D);
                        Actor->SetActorLocationAndRotation(Location, Rotation, false, nullptr, ETeleportType::TeleportPhysics);
                        Actor->SetActorLabel(FPaths::GetBaseFilename(PrefabPath));
                        const FString FolderName = FPaths::MakeValidFileName(LayerName.TrimStartAndEnd(), TEXT('_'));
                        Actor->SetFolderPath(FName(FolderName.IsEmpty() ? TEXT("Other") : *FolderName));

                        if (bImportPhysicsMaterialMetadata && !MaterialString.IsEmpty())
                        {
                            CryImporter::AddTagIfMissing(Actor, FString::Printf(TEXT("CryPhysMat:%s"), *MaterialString));
                        }

                        if (!LayerName.IsEmpty())
                        {
                            LastKnownLocationByLayer.Add(LayerName, WorldPlacement.GetLocation());
                        }
                    }
                }
                else
                {
                    ++UnresolvedMeshCount;
                    if (DebugLoggedUnresolved < 25)
                    {
                        UE_LOG(LogTemp, Warning,
                            TEXT("CryImporter: No %s match for GRP object '%s' Type='%s' Model='%s'. Check Asset Search Root or imported mesh names."),
                            bCga ? TEXT("SkeletalMesh or StaticMesh") : TEXT("StaticMesh"),
                            *ObjectName,
                            *TypeString,
                            *PrefabPath);
                        ++DebugLoggedUnresolved;
                    }
                }
            }
        }

        for (FXmlNode* Child : Node->GetChildrenNodes())
        {
            ParseNode(Child);
        }
    };

    ParseNode(RootNode);
    UE_LOG(LogTemp, Display,
        TEXT("CryImporter: GRP import summary for '%s': model paths=%d, entity direct model paths=%d, entity prototype-library paths=%d, entity without model path=%d, resolved meshes=%d, unresolved meshes=%d, spawned actors=%d, applied poses=%d, assets scanned=%d, embedded entity prototypes=%d, entity library files=%d, entity library prototypes=%d, AssetSearchRoot='%s'."),
        *FPaths::GetCleanFilename(FilePath),
        ObjectModelPathCount,
        EntityModelPathCount,
        EntityPrototypeLibraryPathCount,
        EntityWithoutModelPathCount,
        ResolvedMeshCount,
        UnresolvedMeshCount,
        SpawnedActorCount,
        AppliedPoseCount,
        AssetList.Num(),
        EntityPrototypeModelMaps.EmbeddedPrototypeCount,
        EntityPrototypeModelMaps.LoadedFileCount,
        EntityPrototypeModelMaps.LoadedPrototypeCount,
        *SearchRoot);
}

void FCryImporterModule::ImportVEG(const FString& FilePath)
{
    FString XmlContent;
    if (!FFileHelper::LoadFileToString(XmlContent, *FilePath))
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: Failed to read VEG '%s'."), *FilePath);
        return;
    }

    FXmlFile XmlFile(XmlContent, EConstructMethod::ConstructFromBuffer);
    if (!XmlFile.IsValid())
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: Invalid XML in VEG '%s'."), *FilePath);
        return;
    }

    FXmlNode* RootNode = XmlFile.GetRootNode();
    if (!RootNode || RootNode->GetTag() != TEXT("Vegetation"))
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: VEG '%s' has unexpected root node."), *FilePath);
        return;
    }

    UWorld* World = GEditor ? GEditor->GetEditorSubsystem<UUnrealEditorSubsystem>()->GetEditorWorld() : nullptr;
    if (!World)
    {
        UE_LOG(LogTemp, Warning, TEXT("CryImporter: No editor world available."));
        return;
    }

    if (!PreparePlacementImport(*World))
    {
        return;
    }

    const FScopedTransaction Transaction(LOCTEXT("CryImportVegTransaction", "Import CryEngine VEG"));
    World->Modify();

    TMap<FString, UStaticMesh*> MeshByPathKey;
    TMultiMap<FString, UStaticMesh*> MeshByShortName;

    FAssetRegistryModule& AssetRegistryModule =
        FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry");

    FARFilter Filter;
    const FString SearchRoot = CryImporter::SanitizeAssetSearchRootPath(AssetSearchRootPath);
    AssetSearchRootPath = SearchRoot;
    Filter.PackagePaths.Add(FName(*SearchRoot));
    Filter.ClassPaths.Add(UStaticMesh::StaticClass()->GetClassPathName());
    Filter.bRecursivePaths = true;

    TArray<FAssetData> AssetList;
    AssetRegistryModule.Get().GetAssets(Filter, AssetList);

    for (const FAssetData& Asset : AssetList)
    {
        UStaticMesh* Mesh = Cast<UStaticMesh>(Asset.GetAsset());
        if (!Mesh)
        {
            continue;
        }

        MeshByPathKey.Add(CryImporter::BuildAssetPathKey(Asset), Mesh);

        TArray<FString> NameVariants;
        CryImporter::AddUniqueString(NameVariants, Asset.AssetName.ToString().ToLower());
        CryImporter::AddUniqueString(NameVariants, CryImporter::NormalizeNameKey(Asset.AssetName.ToString()));
        for (const FString& NameKey : NameVariants)
        {
            MeshByShortName.Add(NameKey, Mesh);
        }
    }

    int32 SpawnedCount = 0;
    int32 SkippedObjects = 0;
    int32 DebugLoggedTransforms = 0;
    for (FXmlNode* VegetationObjectNode : RootNode->GetChildrenNodes())
    {
        if (!VegetationObjectNode || VegetationObjectNode->GetTag() != TEXT("VegetationObject"))
        {
            continue;
        }

        const FString PrefabPath = VegetationObjectNode->GetAttribute(TEXT("FileName"));
        const FString MaterialString = VegetationObjectNode->GetAttribute(TEXT("Material"));
        const FString CategoryString = VegetationObjectNode->GetAttribute(TEXT("Category"));
        if (PrefabPath.IsEmpty())
        {
            ++SkippedObjects;
            continue;
        }

        if (bSkipCollisionLikeGeometry
            && (CryImporter::IsCollisionLikeMarker(PrefabPath)
                || CryImporter::IsCollisionLikeMarker(MaterialString)
                || CryImporter::IsCollisionLikeMarker(CategoryString)))
        {
            ++SkippedObjects;
            continue;
        }

        UStaticMesh* SelectedMesh = nullptr;
        if (!CryImporter::TryResolveMeshByCryPath(PrefabPath, MeshByPathKey, MeshByShortName, SelectedMesh) || !SelectedMesh)
        {
            ++SkippedObjects;
            continue;
        }

        const FString MeshName = FPaths::GetBaseFilename(PrefabPath);
        const FString FolderName = FPaths::MakeValidFileName(CategoryString.TrimStartAndEnd(), TEXT('_'));
        const FString VegetationFolder(TEXT("Vegetation"));
        const FName FolderPath(FolderName.IsEmpty() ? VegetationFolder : VegetationFolder / FolderName);

        float ObjectSize = 1.0f;
        if (!CryImporter::TryParseFloat(VegetationObjectNode->GetAttribute(TEXT("Size")), ObjectSize) || ObjectSize <= 0.0f)
        {
            ObjectSize = 1.0f;
        }

        FXmlNode* InstancesNode = nullptr;
        for (FXmlNode* ChildNode : VegetationObjectNode->GetChildrenNodes())
        {
            if (ChildNode && ChildNode->GetTag() == TEXT("Instances"))
            {
                InstancesNode = ChildNode;
                break;
            }
        }

        if (!InstancesNode)
        {
            ++SkippedObjects;
            continue;
        }

        for (FXmlNode* InstanceNode : InstancesNode->GetChildrenNodes())
        {
            if (!InstanceNode || InstanceNode->GetTag() != TEXT("Instance"))
            {
                continue;
            }

            FVector CryPos = FVector::ZeroVector;
            if (!CryImporter::ParseVector3Csv(InstanceNode->GetAttribute(TEXT("Pos")), CryPos))
            {
                continue;
            }

            const FVector LocalPosition = CryImporter::ConvertCryPositionToUE(CryPos);
            const FVector RotatedPosition = CryImporter::ApplyGlobalGroupYawToPosition(LocalPosition);
            const FVector Location = CryImporter::CalibratePlacementPosition(
                CryImporter::BuildFinalPlacementLocation(CryPos), PlacementScaleXY, PlacementOffsetXY);

            if (DebugLoggedTransforms < 5)
            {
                UE_LOG(LogTemp, Display,
                    TEXT("CryImporter: VEG transform '%s' cryPos=(%.3f, %.3f, %.3f) localUE=(%.3f, %.3f, %.3f) rotated=(%.3f, %.3f, %.3f) offset=(%.3f, %.3f, %.3f) final=(%.3f, %.3f, %.3f)"),
                    *FPaths::GetBaseFilename(PrefabPath),
                    CryPos.X, CryPos.Y, CryPos.Z,
                    LocalPosition.X, LocalPosition.Y, LocalPosition.Z,
                    RotatedPosition.X, RotatedPosition.Y, RotatedPosition.Z,
                    CryImporter::GlobalPlacementOffset.X, CryImporter::GlobalPlacementOffset.Y, CryImporter::GlobalPlacementOffset.Z,
                    Location.X, Location.Y, Location.Z);
                ++DebugLoggedTransforms;
            }

            FRotator Rotation = FRotator::ZeroRotator;
            const FString InstanceAngles = InstanceNode->GetAttribute(TEXT("Angles"));
            const FString ObjectAngles = VegetationObjectNode->GetAttribute(TEXT("Angles"));
            const FString AnglesString = !InstanceAngles.IsEmpty() ? InstanceAngles : ObjectAngles;
            FVector CryAngles = FVector::ZeroVector;
            if (CryImporter::ParseVector3Csv(AnglesString, CryAngles))
            {
                Rotation = CryImporter::BuildFinalPlacementRotation(CryAngles);
            }

            // In .veg files, per-instance Scale is typically the final baked scale.
            // VegetationObject Size is more of a brush/preset value; use it only as fallback.
            float InstanceScale = 0.0f;
            if (!CryImporter::TryParseFloat(InstanceNode->GetAttribute(TEXT("Scale")), InstanceScale) || InstanceScale <= 0.0f)
            {
                InstanceScale = ObjectSize > 0.0f ? ObjectSize : 1.0f;
            }

            const float FinalUniformScale = InstanceScale;
            const FVector Scale3D = CryImporter::ConvertCryScaleToUE(
                FVector(FinalUniformScale, FinalUniformScale, FinalUniformScale));

            AStaticMeshActor* Actor = World->SpawnActor<AStaticMeshActor>(Location, Rotation);
            if (!Actor)
            {
                continue;
            }

            Actor->SetFlags(RF_Transactional);
            Actor->Modify();

            if (UStaticMeshComponent* MeshComp = Actor->GetStaticMeshComponent())
            {
                MeshComp->SetStaticMesh(SelectedMesh);
            }

            Actor->SetActorScale3D(Scale3D);
            Actor->SetActorLocationAndRotation(Location, Rotation, false, nullptr, ETeleportType::TeleportPhysics);
            Actor->SetActorLabel(MeshName);
            Actor->SetFolderPath(FolderPath);
            if (bImportPhysicsMaterialMetadata && !MaterialString.IsEmpty())
            {
                CryImporter::AddTagIfMissing(Actor, FString::Printf(TEXT("CryPhysMat:%s"), *MaterialString));
            }
            ++SpawnedCount;
        }
    }

    UE_LOG(LogTemp, Display, TEXT("CryImporter: VEG import complete. Spawned %d instance(s), skipped %d vegetation object(s)."), SpawnedCount, SkippedObjects);
}

#undef LOCTEXT_NAMESPACE
IMPLEMENT_MODULE(FCryImporterModule, CryImporter)


























