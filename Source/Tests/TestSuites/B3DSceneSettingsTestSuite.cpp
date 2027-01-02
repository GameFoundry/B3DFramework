//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DSceneSettingsTestSuite.h"

#include "B3DUnitTestComponents.h"
#include "FileSystem/B3DDataStream.h"
#include "Navigation/B3DNavigationSceneSettings.h"
#include "Physics/B3DPhysics.h"
#include "Physics/B3DPhysicsSceneSettings.h"
#include "Reflection/B3DRTTIType.h"
#include "RTTI/B3DSceneSettingsRTTI.h"
#include "RTTI/B3DStringRTTI.h"
#include "Scene/B3DScene.h"
#include "Scene/B3DSceneInstance.h"
#include "Scene/B3DSceneObject.h"
#include "Serialization/B3DBinarySerializer.h"
#include "Utility/B3DUtility.h"

using namespace b3d;

namespace b3d
{
	/** Settings that the framework doesn't know about. */
	struct UnitTestSceneSettings : SceneSettings
	{
		String Name = "Default";

		static RTTIType* GetRttiStatic();
		RTTIType* GetRtti() const override { return GetRttiStatic(); }
	};

	class UnitTestSceneSettingsRTTI : public TRTTIType<UnitTestSceneSettings, SceneSettings, UnitTestSceneSettingsRTTI>
	{
	private:
		B3D_RTTI_BEGIN_MEMBERS
			B3D_RTTI_MEMBER(Name, 0)
		B3D_RTTI_END_MEMBERS

	public:
		const String& GetRttiName() override
		{
			static String name = "UnitTestSceneSettings";
			return name;
		}

		u32 GetRttiId() const override { return TID_UnitTestSceneSettings; }
		TShared<IReflectable> NewRttiObject() override { return B3DMakeShared<UnitTestSceneSettings>(); }
	};

	RTTIType* UnitTestSceneSettings::GetRttiStatic() { return UnitTestSceneSettingsRTTI::Instance(); }

	/** Settings that share one native type, and are told apart by their name. Settings defined in script code work the same way. */
	struct UnitTestNamedSceneSettings : UnitTestSceneSettings
	{
		UnitTestNamedSceneSettings() = default;

		UnitTestNamedSceneSettings(const String& name, u32 value)
			: Value(value)
		{
			Name = name;
		}

		bool TypeEquals(const SceneSettings& other) const override
		{
			return SceneSettings::TypeEquals(other) && Name == static_cast<const UnitTestNamedSceneSettings&>(other).Name;
		}

		u32 Value = 0;
	};
} // namespace b3d

static const Vector3 kMoonGravity(0.0f, -1.622f, 0.0f);

/** Creates physics settings with the provided gravity. */
static PhysicsSceneSettings CreatePhysicsSettings(const Vector3& gravity)
{
	PhysicsSceneSettings settings;
	settings.Gravity = gravity;

	return settings;
}

/** Saves a scene to memory. */
static TShared<MemoryDataStream> Save(const HScene& scene)
{
	const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
	BinarySerializer serializer;
	serializer.Encode(scene.Get(), stream);

	return stream;
}

/** Loads a scene from memory. */
static TShared<Scene> Load(const TShared<MemoryDataStream>& stream)
{
	stream->Seek(0);
	BinarySerializer serializer;
	RTTIOperationEngineContext context;

	return B3DRTTICast<Scene>(serializer.Decode(stream, (u32)stream->Size(), context));
}

SceneSettingsTestSuite::SceneSettingsTestSuite()
	: TestSuite("SceneSettingsTestSuite")
{
	B3D_ADD_TEST(SceneSettingsTestSuite::TestChangeSettings)
	B3D_ADD_TEST(SceneSettingsTestSuite::TestSerialization)
	B3D_ADD_TEST(SceneSettingsTestSuite::TestUnknownType)
	B3D_ADD_TEST(SceneSettingsTestSuite::TestInstantiate)
	B3D_ADD_TEST(SceneSettingsTestSuite::TestReplaceContents)
	B3D_ADD_TEST(SceneSettingsTestSuite::TestClonedSettings)
	B3D_ADD_TEST(SceneSettingsTestSuite::TestSharedNativeType)
	B3D_ADD_TEST(SceneSettingsTestSuite::TestGravity)
}

void SceneSettingsTestSuite::TestChangeSettings()
{
	const TShared<SceneInstance> sceneInstance = SceneInstance::Create("TestChangeSettings");
	u32 changeCount = 0;
	HEvent changedEvent = sceneInstance->OnSettingsChanged.Connect([&changeCount] { changeCount++; });

	B3D_TEST_ASSERT(sceneInstance->GetSettings<PhysicsSceneSettings>().Gravity == Vector3(0.0f, -9.81f, 0.0f))
	B3D_TEST_ASSERT(sceneInstance->GetSettings<NavigationSceneSettings>().BuildSettings.Agents.size() == 1)
	B3D_TEST_ASSERT(sceneInstance->GetSettings<NavigationSceneSettings>().BuildSettings.Validate())
	B3D_TEST_ASSERT(sceneInstance->GetSettings<UnitTestSceneSettings>().Name == "Default")
	B3D_TEST_ASSERT(changeCount == 0)

	// Each type is changed separately, and later changes to the provided object have no effect
	UnitTestSceneSettings settings;
	settings.Name = "First";
	sceneInstance->SetSettings(settings);
	settings.Name = "Second";
	B3D_TEST_ASSERT(sceneInstance->GetSettings<UnitTestSceneSettings>().Name == "First")
	B3D_TEST_ASSERT(sceneInstance->GetSettings<PhysicsSceneSettings>().Gravity == Vector3(0.0f, -9.81f, 0.0f))

	sceneInstance->SetSettings(CreatePhysicsSettings(kMoonGravity));
	sceneInstance->SetSettings(settings);
	B3D_TEST_ASSERT(sceneInstance->GetSettings<UnitTestSceneSettings>().Name == "Second")
	B3D_TEST_ASSERT(sceneInstance->GetSettings<PhysicsSceneSettings>().Gravity == kMoonGravity)
	B3D_TEST_ASSERT(changeCount == 3)

	// Settings can be replaced by themselves
	sceneInstance->SetSettings(sceneInstance->GetSettings<UnitTestSceneSettings>());
	B3D_TEST_ASSERT(sceneInstance->GetSettings<UnitTestSceneSettings>().Name == "Second")

	sceneInstance->Clear();
	B3D_TEST_ASSERT(sceneInstance->GetSettings<UnitTestSceneSettings>().Name == "Default")
	B3D_TEST_ASSERT(sceneInstance->GetSettings<PhysicsSceneSettings>().Gravity == Vector3(0.0f, -9.81f, 0.0f))
	B3D_TEST_ASSERT(changeCount == 5)

	changedEvent.Disconnect();
	sceneInstance->Destroy();
}

void SceneSettingsTestSuite::TestSerialization()
{
	const TShared<SceneInstance> sceneInstance = SceneInstance::Create("TestSerialization");
	sceneInstance->CreateSceneObject("Object");

	for(const u32 agentCount : { 0, 1, 2 })
	{
		NavigationSceneSettings navigationSettings;
		navigationSettings.BuildSettings.Grid.CellSize = 0.3f;
		navigationSettings.BuildSettings.Agents.resize(agentCount);
		for(u32 agentIndex = 0; agentIndex < agentCount; agentIndex++)
			navigationSettings.BuildSettings.Agents[agentIndex].Radius = 0.5f + (float)agentIndex;

		UnitTestSceneSettings unitTestSettings;
		unitTestSettings.Name = "Saved";

		sceneInstance->SetSettings(navigationSettings);
		sceneInstance->SetSettings(unitTestSettings);

		const TShared<Scene> scene = Load(Save(Scene::Create(sceneInstance)));
		B3D_TEST_ASSERT(scene != nullptr)
		B3D_TEST_ASSERT(scene->GetSettings<NavigationSceneSettings>().BuildSettings.Agents.size() == agentCount)
		B3D_TEST_ASSERT(scene->GetSettings<NavigationSceneSettings>().BuildSettings.GenerateHash() == navigationSettings.BuildSettings.GenerateHash())
		B3D_TEST_ASSERT(scene->GetSettings<UnitTestSceneSettings>().Name == "Saved")
		B3D_TEST_ASSERT(scene->GetSettings<PhysicsSceneSettings>().Gravity == Vector3(0.0f, -9.81f, 0.0f))
	}

	sceneInstance->Destroy();
}

void SceneSettingsTestSuite::TestUnknownType()
{
	const TShared<SceneInstance> sceneInstance = SceneInstance::Create("TestUnknownType");
	sceneInstance->CreateSceneObject("Object");
	sceneInstance->SetSettings(UnitTestSceneSettings());
	sceneInstance->SetSettings(CreatePhysicsSettings(kMoonGravity));

	// Change the type to one that doesn't exist
	const TShared<MemoryDataStream> stream = Save(Scene::Create(sceneInstance));
	const u32 typeId = TID_UnitTestSceneSettings;
	const u32 unknownTypeId = 0x00FFFF00;
	u32 replacedCount = 0;
	for(u8* data = stream->Data(); data + sizeof(u32) <= stream->Data() + stream->Size(); data++)
	{
		if(memcmp(data, &typeId, sizeof(u32)) != 0)
			continue;

		memcpy(data, &unknownTypeId, sizeof(u32));
		replacedCount++;
	}
	B3D_TEST_ASSERT(replacedCount > 0)

	LoggingScope loggingScope(*this);
	loggingScope.ExpectWarning("Ignoring scene settings of an unknown type");
	const TShared<Scene> scene = Load(stream);
	B3D_TEST_ASSERT(scene != nullptr)
	B3D_TEST_ASSERT(scene->GetSettings<UnitTestSceneSettings>().Name == "Default")
	B3D_TEST_ASSERT(scene->GetSettings<PhysicsSceneSettings>().Gravity == kMoonGravity)

	const TShared<SceneInstance> loadedInstance = scene->Instantiate();
	B3D_TEST_ASSERT(loadedInstance->GetRoot()->FindChild("Object") != nullptr)

	loadedInstance->Destroy();
	sceneInstance->Destroy();
}

void SceneSettingsTestSuite::TestInstantiate()
{
	const TShared<SceneInstance> sceneInstance = SceneInstance::Create("TestInstantiate");
	sceneInstance->CreateSceneObject("Object")->AddComponent<UnitTestComponentA>();

	const HScene scene = Scene::Create(sceneInstance->GetRoot());
	B3D_TEST_ASSERT(scene->GetSettings<PhysicsSceneSettings>().Gravity == Vector3(0.0f, -9.81f, 0.0f))
	scene->SetSettings(CreatePhysicsSettings(kMoonGravity));

	const TShared<SceneInstance> newInstance = scene->Instantiate();
	B3D_TEST_ASSERT(newInstance->GetSettings<PhysicsSceneSettings>().Gravity == kMoonGravity)
	B3D_TEST_ASSERT(newInstance->GetRoot()->FindChild("Object")->GetComponent<UnitTestComponentA>()->GravityWhenCreated == kMoonGravity)

	// Settings that the scene doesn't have are reset
	UnitTestSceneSettings unitTestSettings;
	unitTestSettings.Name = "Existing";
	TShared<SceneInstance> existingInstance = SceneInstance::Create("TestInstantiateExisting");
	existingInstance->SetSettings(unitTestSettings);

	u32 changeCount = 0;
	HEvent changedEvent = existingInstance->OnSettingsChanged.Connect([&changeCount] { changeCount++; });
	scene->Instantiate(existingInstance);
	B3D_TEST_ASSERT(changeCount == 1)
	B3D_TEST_ASSERT(existingInstance->GetSettings<UnitTestSceneSettings>().Name == "Default")
	B3D_TEST_ASSERT(existingInstance->GetSettings<PhysicsSceneSettings>().Gravity == kMoonGravity)
	B3D_TEST_ASSERT(existingInstance->GetRoot()->FindChild("Object")->GetComponent<UnitTestComponentA>()->GravityWhenCreated == kMoonGravity)

	// Changes to one don't affect the others
	existingInstance->SetSettings(CreatePhysicsSettings(Vector3::kZero));
	B3D_TEST_ASSERT(scene->GetSettings<PhysicsSceneSettings>().Gravity == kMoonGravity)
	B3D_TEST_ASSERT(newInstance->GetSettings<PhysicsSceneSettings>().Gravity == kMoonGravity)

	changedEvent.Disconnect();
	existingInstance->Destroy();
	newInstance->Destroy();
	sceneInstance->Destroy();
}

void SceneSettingsTestSuite::TestReplaceContents()
{
	const TShared<SceneInstance> sceneInstance = SceneInstance::Create("TestReplaceContents");
	UnitTestSceneSettings unitTestSettings;
	unitTestSettings.Name = "Old";
	sceneInstance->SetSettings(unitTestSettings);

	const HScene scene = Scene::Create(sceneInstance);
	B3D_TEST_ASSERT(scene->GetSettings<UnitTestSceneSettings>().Name == "Old")

	sceneInstance->Clear();
	sceneInstance->CreateSceneObject("New");
	sceneInstance->SetSettings(CreatePhysicsSettings(kMoonGravity));
	scene->ReplaceContents(sceneInstance);
	B3D_TEST_ASSERT(scene->GetSettings<UnitTestSceneSettings>().Name == "Default")
	B3D_TEST_ASSERT(scene->GetSettings<PhysicsSceneSettings>().Gravity == kMoonGravity)
	B3D_TEST_ASSERT(scene->GetRoot()->FindChild("New") != nullptr)

	sceneInstance->Destroy();
}

void SceneSettingsTestSuite::TestClonedSettings()
{
	const TShared<UnitTestSceneSettings> settings = B3DMakeShared<UnitTestSceneSettings>();
	SceneSettingsCollection collection;
	B3D_TEST_ASSERT(collection.Find(*settings) == nullptr)

	// The type is only known at runtime, as when called from script code
	settings->Name = "Cloned";
	collection.SetShared(settings->Clone());
	settings->Name = "Changed";
	B3D_TEST_ASSERT(collection.Get<UnitTestSceneSettings>().Name == "Cloned")
	B3D_TEST_ASSERT(collection.Find(PhysicsSceneSettings()) == nullptr)

	const SceneSettings* const foundSettings = collection.Find(*settings);
	B3D_TEST_ASSERT(foundSettings == &collection.Get<UnitTestSceneSettings>())

	const TShared<UnitTestSceneSettings> clone = B3DRTTICast<UnitTestSceneSettings>(foundSettings->Clone());
	B3D_TEST_ASSERT(clone != nullptr && clone->Name == "Cloned")
	clone->Name = "Changed";
	B3D_TEST_ASSERT(collection.Get<UnitTestSceneSettings>().Name == "Cloned")
}

void SceneSettingsTestSuite::TestSharedNativeType()
{
	SceneSettingsCollection collection;
	collection.SetShared(B3DMakeShared<UnitTestNamedSceneSettings>("First", 1));
	collection.SetShared(B3DMakeShared<UnitTestNamedSceneSettings>("Second", 2));

	const auto fnGetValue = [&collection](const String& name)
	{
		const SceneSettings* const settings = collection.Find(UnitTestNamedSceneSettings(name, 0));
		return settings != nullptr ? static_cast<const UnitTestNamedSceneSettings*>(settings)->Value : 0;
	};

	B3D_TEST_ASSERT(fnGetValue("First") == 1)
	B3D_TEST_ASSERT(fnGetValue("Second") == 2)
	B3D_TEST_ASSERT(fnGetValue("Third") == 0)

	collection.SetShared(B3DMakeShared<UnitTestNamedSceneSettings>("First", 3));
	B3D_TEST_ASSERT(fnGetValue("First") == 3)
	B3D_TEST_ASSERT(fnGetValue("Second") == 2)
}

void SceneSettingsTestSuite::TestGravity()
{
	const TShared<SceneInstance> sceneInstance = SceneInstance::Create("TestGravity");
	const TShared<PhysicsScene>& physicsScene = sceneInstance->GetPhysicsScene();
	B3D_TEST_ASSERT(physicsScene->GetGravity() == Vector3(0.0f, -9.81f, 0.0f))

	sceneInstance->SetSettings(CreatePhysicsSettings(kMoonGravity));
	B3D_TEST_ASSERT(physicsScene->GetGravity() == kMoonGravity)

	const TShared<SceneInstance> otherInstance = Scene::Create(sceneInstance)->Instantiate();
	B3D_TEST_ASSERT(otherInstance->GetPhysicsScene()->GetGravity() == kMoonGravity)

	sceneInstance->Clear();
	B3D_TEST_ASSERT(physicsScene->GetGravity() == Vector3(0.0f, -9.81f, 0.0f))
	B3D_TEST_ASSERT(otherInstance->GetPhysicsScene()->GetGravity() == kMoonGravity)

	otherInstance->Destroy();
	sceneInstance->Destroy();
}
