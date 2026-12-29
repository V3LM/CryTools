#include "CryImporterModule.h"

#include "AssetRegistry/AssetData.h"
#include "Editor.h"
#include "Engine/Selection.h"
#include "FoliageType_InstancedStaticMesh.h"
#include "PropertyCustomizationHelpers.h"
#include "Styling/AppStyle.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "FCryImporterModule"

TSharedRef<SDockTab> FCryImporterModule::OnSpawnPluginTab(const FSpawnTabArgs& SpawnTabArgs)
{
    struct FCategory
    {
        FText Label;
        TSharedRef<SWidget> Content;
    };

    const FCategory Categories[] = {
        { LOCTEXT("ImportCategory", "Import"), BuildImportPanel() },
        { LOCTEXT("StaticMeshCategory", "Static Meshes"), BuildStaticMeshPanel() },
        { LOCTEXT("FoliageCategory", "Foliage"), BuildFoliagePanel() },
        { LOCTEXT("LandscapeCategory", "Landscape"), BuildLandscapePanel() },
    };

    const TSharedRef<SWrapBox> Navigation = SNew(SWrapBox)
        .UseAllottedSize(true)
        .InnerSlotPadding(FVector2D(12.0f, 4.0f));
    const TSharedRef<SWidgetSwitcher> Pages = SNew(SWidgetSwitcher);

    for (int32 Index = 0; Index < UE_ARRAY_COUNT(Categories); ++Index)
    {
        Navigation->AddSlot()
        [
            SNew(SCheckBox)
            .Style(FAppStyle::Get(), "RadioButton")
            .IsChecked_Lambda([Pages, Index]()
            {
                return Pages->GetActiveWidgetIndex() == Index
                    ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
            })
            .OnCheckStateChanged_Lambda([Pages, Index](ECheckBoxState State)
            {
                if (State == ECheckBoxState::Checked)
                {
                    Pages->SetActiveWidgetIndex(Index);
                }
            })
            [
                SNew(STextBlock).Text(Categories[Index].Label)
            ]
        ];

        Pages->AddSlot()
        [
            SNew(SScrollBox)
            .ScrollWhenFocusChanges(EScrollWhenFocusChanges::InstantScroll)
            + SScrollBox::Slot()
            .Padding(12.0f)
            [
                Categories[Index].Content
            ]
        ];
    }
    Pages->SetActiveWidgetIndex(0);

    return SNew(SDockTab)
        .TabRole(ETabRole::NomadTab)
        [
            SNew(SVerticalBox)
            + SVerticalBox::Slot()
            .AutoHeight()
            [
                SNew(SBorder)
                .BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
                .Padding(FMargin(12.0f, 8.0f))
                [
                    Navigation
                ]
            ]
            + SVerticalBox::Slot()
            .FillHeight(1.0f)
            [
                Pages
            ]
        ];
}

TSharedRef<SWidget> FCryImporterModule::BuildImportPanel()
{
    return SNew(SVerticalBox)
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 12.0f)
        [
            SNew(STextBlock)
            .AutoWrapText(true)
            .Text(LOCTEXT("PlacementHelp", "Place GRP or VEG objects using existing Unreal static meshes under the asset search root."))
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 4.0f)
        [
            SNew(STextBlock).Text(LOCTEXT("AssetSearchRootLabel", "Asset Search Root"))
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 12.0f)
        [
            SNew(SHorizontalBox)
            + SHorizontalBox::Slot()
            .FillWidth(1.0f)
            [
                SNew(SEditableTextBox)
                .Text_Lambda([this]() { return FText::FromString(AssetSearchRootPath); })
                .HintText(LOCTEXT("AssetSearchRootHint", "/Game/Objects"))
                .OnTextCommitted_Raw(this, &FCryImporterModule::OnAssetSearchPathCommitted)
            ]
            + SHorizontalBox::Slot()
            .AutoWidth()
            .Padding(8.0f, 0.0f, 0.0f, 0.0f)
            [
                SNew(SButton)
                .Text(LOCTEXT("AssetSearchRootReset", "Reset"))
                .ToolTipText(LOCTEXT("AssetSearchRootResetTooltip", "Restore the default asset search root."))
                .OnClicked_Raw(this, &FCryImporterModule::HandleResetAssetSearchPathClicked)
            ]
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        [
            SNew(SButton)
            .Text(LOCTEXT("ImportButtonText", "Import GRP (.grp)"))
            .OnClicked_Raw(this, &FCryImporterModule::HandleImportButtonClicked)
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 6.0f, 0.0f, 0.0f)
        [
            SNew(SButton)
            .Text(LOCTEXT("ImportVEGButtonText", "Import VEG (.veg)"))
            .OnClicked_Raw(this, &FCryImporterModule::HandleImportVEGButtonClicked)
        ];
}

TSharedRef<SWidget> FCryImporterModule::BuildStaticMeshPanel()
{
    return SNew(SVerticalBox)
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 12.0f)
        [
            SNew(STextBlock)
            .AutoWrapText(true)
            .Text(LOCTEXT("ActorSelectionHelp", "Select actors in the viewport or World Outliner. Snapping uses their pivots."))
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        [
            SNew(SButton)
            .Text(LOCTEXT("SnapSelectionToLandscapeButton", "Snap to Landscape"))
            .ToolTipText(LOCTEXT("SnapSelectionToLandscapeTooltip", "Move selected actors with static meshes vertically to the Landscape."))
            .OnClicked_Raw(this, &FCryImporterModule::HandleSnapSelectionToLandscapeClicked)
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 6.0f, 0.0f, 0.0f)
        [
            SNew(SButton)
            .Text(LOCTEXT("ExportActorsButton", "Export Selected Actors to JSON..."))
            .IsEnabled_Lambda([]
            {
                const USelection* Selection = GEditor ? GEditor->GetSelectedActors() : nullptr;
                return Selection && Selection->Num() > 0;
            })
            .OnClicked_Raw(this, &FCryImporterModule::HandleExportButtonClicked)
        ];
}

TSharedRef<SWidget> FCryImporterModule::BuildFoliagePanel()
{
    return SNew(SVerticalBox)
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 8.0f)
        [
            SNew(STextBlock)
            .Text(LOCTEXT("FoliageFromActorsTitle", "Static Mesh Actors to Foliage"))
            .Font(FAppStyle::GetFontStyle("DetailsView.CategoryFontStyle"))
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 4.0f)
        [
            SNew(STextBlock).Text(LOCTEXT("FoliageTypeLabel", "Foliage Type (Optional)"))
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        [
            SNew(SObjectPropertyEntryBox)
            .AllowedClass(UFoliageType_InstancedStaticMesh::StaticClass())
            .AllowClear(true)
            .DisplayThumbnail(false)
            .ObjectPath_Lambda([this]() { return ConversionFoliageTypePath.ToString(); })
            .OnObjectChanged_Lambda([this](const FAssetData& Asset)
            {
                ConversionFoliageTypePath = Asset.GetSoftObjectPath();
            })
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 6.0f, 0.0f, 8.0f)
        [
            SNew(STextBlock)
            .AutoWrapText(true)
            .Text(LOCTEXT("FoliageTypeHelp", "Choose a saved Foliage Type to share settings between levels. Only actors using its mesh are converted. Clear the picker to use local types."))
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        [
            SNew(SButton)
            .Text(LOCTEXT("ConvertSelectionToFoliageButtonText", "Convert Static Mesh Actors to Foliage"))
            .ToolTipText(LOCTEXT("ConvertSelectionToFoliageTooltip", "Replace selected Static Mesh Actors with foliage instances. This can be undone."))
            .OnClicked_Raw(this, &FCryImporterModule::HandleConvertSelectionToFoliageClicked)
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 16.0f)
        [
            SNew(SSeparator)
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 8.0f)
        [
            SNew(STextBlock)
            .Text(LOCTEXT("FoliageToActorsTitle", "Foliage to Static Mesh Actors"))
            .Font(FAppStyle::GetFontStyle("DetailsView.CategoryFontStyle"))
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 8.0f)
        [
            SNew(STextBlock)
            .AutoWrapText(true)
            .Text(LOCTEXT("FoliageSelectionHelp", "In Foliage Mode (Shift+3), use Select or Lasso to choose the instances to restore."))
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        [
            SNew(SButton)
            .Text(LOCTEXT("ConvertFoliageToActorsButton", "Convert Foliage to Static Mesh Actors"))
            .ToolTipText(LOCTEXT("ConvertFoliageToActorsTooltip", "Create a separate actor at the world transform of each selected static-mesh foliage instance."))
            .OnClicked_Raw(this, &FCryImporterModule::HandleConvertFoliageToActorsClicked)
        ];
}

TSharedRef<SWidget> FCryImporterModule::BuildLandscapePanel()
{
    return SNew(SVerticalBox)
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 12.0f)
        [
            SNew(STextBlock)
            .AutoWrapText(true)
            .Text(LOCTEXT("LandscapeSmoothHelp", "Select one Landscape actor. This tool requires a Landscape without Edit Layers."))
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 4.0f)
        [
            SNew(STextBlock).Text(LOCTEXT("LandscapeSmoothStrengthLabel", "Smooth Strength"))
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 12.0f)
        [
            SNew(SSpinBox<float>)
            .MinValue(0.0f)
            .MaxValue(1.0f)
            .MinSliderValue(0.0f)
            .MaxSliderValue(1.0f)
            .Delta(0.05f)
            .Value_Lambda([this]() { return LandscapeSmoothStrength; })
            .OnValueChanged_Lambda([this](float Value) { LandscapeSmoothStrength = Value; })
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 6.0f)
        [
            SNew(SCheckBox)
            .IsChecked_Raw(this, &FCryImporterModule::GetLandscapeSmoothPreserveMeanState)
            .OnCheckStateChanged_Raw(this, &FCryImporterModule::OnLandscapeSmoothPreserveMeanChanged)
            [
                SNew(STextBlock).Text(LOCTEXT("LandscapeSmoothPreserveMean", "Preserve Average Height"))
            ]
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 6.0f)
        [
            SNew(SCheckBox)
            .IsChecked_Raw(this, &FCryImporterModule::GetLandscapeSmoothBilateralState)
            .OnCheckStateChanged_Raw(this, &FCryImporterModule::OnLandscapeSmoothBilateralChanged)
            [
                SNew(STextBlock).Text(LOCTEXT("LandscapeSmoothBilateral", "Preserve Shape (Bilateral)"))
            ]
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        .Padding(0.0f, 0.0f, 0.0f, 12.0f)
        [
            SNew(SHorizontalBox)
            .IsEnabled_Lambda([this]() { return bLandscapeSmoothUseBilateral; })
            + SHorizontalBox::Slot()
            .AutoWidth()
            .VAlign(VAlign_Center)
            .Padding(0.0f, 0.0f, 8.0f, 0.0f)
            [
                SNew(STextBlock).Text(LOCTEXT("LandscapeSmoothRangeSigmaLabel", "Height Preserve"))
            ]
            + SHorizontalBox::Slot()
            .FillWidth(1.0f)
            [
                SNew(SEditableTextBox)
                .Text_Lambda([this]() { return FText::AsNumber(LandscapeSmoothRangeSigma); })
                .ToolTipText(LOCTEXT("LandscapeSmoothRangeSigmaTip", "Bilateral range in heightmap units. Lower values preserve edges more strongly."))
                .OnTextCommitted_Raw(this, &FCryImporterModule::OnLandscapeSmoothRangeSigmaCommitted)
            ]
        ]
        + SVerticalBox::Slot()
        .AutoHeight()
        [
            SNew(SButton)
            .Text(LOCTEXT("LandscapeAutoSmoothButton", "Smooth Landscape"))
            .OnClicked_Raw(this, &FCryImporterModule::HandleLandscapeSmoothClicked)
        ];
}

#undef LOCTEXT_NAMESPACE
