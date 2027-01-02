#pragma once

#include "IEditor.h"
#include "Include/IObjectManager.h"
#include "Objects/Entity.h"
#include <ICryAnimation.h>
#include <IEntitySystem.h>
#include <ISystem.h>
#include <IXml.h>
#include <string.h>

namespace CryToolsPoseExport
{
    static void WriteMatrix(IXmlNode& Node, const Matrix44& Matrix, bool bReference)
    {
        Node.setAttr(bReference ? "RefX" : "X", Vec3(Matrix(0, 0), Matrix(0, 1), Matrix(0, 2)));
        Node.setAttr(bReference ? "RefY" : "Y", Vec3(Matrix(1, 0), Matrix(1, 1), Matrix(1, 2)));
        Node.setAttr(bReference ? "RefZ" : "Z", Vec3(Matrix(2, 0), Matrix(2, 1), Matrix(2, 2)));
        Node.setAttr(bReference ? "RefPos" : "Pos", Matrix.GetTranslationOLD());
    }

    static void CollectPose(IEditor& Editor, IXmlNode& ExportedObject, IXmlNode& Output)
    {
        GUID Id;
        if (!ExportedObject.isTag("Object") || !ExportedObject.getAttr("Id", Id))
        {
            return;
        }
        CEntity* EditorEntity = DYNAMIC_DOWNCAST(CEntity, Editor.GetObjectManager()->FindObject(Id));
        IEntity* Entity = EditorEntity ? EditorEntity->GetIEntity() : 0;
        ICryCharInstance* Current = Entity ? Entity->GetCharacter(0) : 0;
        ICryCharModel* Model = Current ? Current->GetModel() : 0;
        const char* Filename = Model ? Model->GetFileName() : 0;
        const char* Extension = Filename ? strrchr(Filename, '.') : 0;
        if (!Extension || _stricmp(Extension, ".cga") != 0)
        {
            return;
        }

        ICryCharManager* Manager = Editor.GetSystem()->GetIAnimationSystem();
        ICryCharInstance* Reference = Manager ? Manager->MakeCharacter(Filename) : 0;
        if (!Reference || Reference == Current)
        {
            return;
        }
        Reference->EnableTimeUpdate(false);
        // Evaluating the CGA bounds populates its model-space node matrices without advancing animation.
        Vec3 BoundsMin, BoundsMax;
        Reference->GetBBox(BoundsMin, BoundsMax);
        Current->GetBBox(BoundsMin, BoundsMax);

        XmlNodeRef Object = Editor.GetSystem()->CreateXmlNode("Object");
        Object->setAttr("Id", Id);
        for (int Index = 0; Index < Model->NumBones(); ++Index)
        {
            const char* Name = Model->GetBoneName(Index);
            if (!Name || !*Name)
            {
                continue;
            }
            ICryBone* CurrentBone = Current->GetBoneByName(Name);
            ICryBone* ReferenceBone = Reference->GetBoneByName(Name);
            if (CurrentBone && ReferenceBone)
            {
                XmlNodeRef Bone = Object->newChild("Bone");
                Bone->setAttr("Name", Name);
                WriteMatrix(*Bone, ReferenceBone->GetAbsoluteMatrix(), true);
                WriteMatrix(*Bone, CurrentBone->GetAbsoluteMatrix(), false);
            }
        }
        Manager->RemoveCharacter(Reference);
        if (Object->getChildCount() > 0)
        {
            Output.addChild(Object);
        }
    }

    static void CollectFromTree(IEditor& Editor, IXmlNode& Node, IXmlNode& Output)
    {
        CollectPose(Editor, Node, Output);
        for (int Index = 0; Index < Node.getChildCount(); ++Index)
        {
            XmlNodeRef Child = Node.getChild(Index);
            CollectFromTree(Editor, *Child, Output);
        }
    }

    static bool Save(IEditor& Editor, const XmlNodeRef& Group, const CString& GroupPath)
    {
        const int Extension = GroupPath.ReverseFind('.');
        const CString PosePath = (Extension >= 0 ? GroupPath.Left(Extension) : GroupPath) + ".poses.xml";
        XmlNodeRef Output = Editor.GetSystem()->CreateXmlNode("CryToolsPoses");
        Output->setAttr("Version", 1);
        CollectFromTree(Editor, *Group, *Output);
        return Output->saveToFile(PosePath);
    }
}
