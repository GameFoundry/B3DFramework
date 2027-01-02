//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#include "B3DPhysicsTestSuite.h"

#include "Components/B3DBoxCollider.h"
#include "Components/B3DCapsuleCollider.h"
#include "Components/B3DCharacterController.h"
#include "Components/B3DFixedJoint.h"
#include "Components/B3DMeshCollider.h"
#include "Components/B3DPlaneCollider.h"
#include "Components/B3DRigidbody.h"
#include "Components/B3DSphereCollider.h"
#include "ECS/B3DRegistry.h"
#include "FileSystem/B3DDataStream.h"
#include "GpuBackend/B3DVertexDescription.h"
#include "Math/B3DAABox.h"
#include "Mesh/B3DMeshData.h"
#include "Physics/B3DColliderTriangles.h"
#include "Physics/B3DPhysics.h"
#include "Physics/B3DPhysicsMesh.h"
#include "Scene/B3DSceneInstance.h"
#include "Scene/B3DSceneObject.h"
#include "Serialization/B3DBinarySerializer.h"
#include "Utility/B3DShapeMeshes3D.h"

using namespace b3d;

/** Bounds large enough for all shapes used by the tests. */
static const AABox kTestBounds(Vector3(-100.0f, -100.0f, -100.0f), Vector3(100.0f, 100.0f, 100.0f));

/** Returns world space triangles of all shapes of a collider. */
static ColliderTriangles GetColliderTriangles(const Collider& collider, const AABox& planeBounds = kTestBounds)
{
	ColliderTriangles triangles;
	for(const auto& shape : collider.GetShapes())
		triangles.AddShape(shape->GetShapeInformation(), shape->GetWorldTransform(), planeBounds);

	return triangles;
}

/** Returns the direction the front side of a triangle with clockwise winding faces. The length is twice the triangle's area. */
static Vector3 GetTriangleDirection(const Vector3& a, const Vector3& b, const Vector3& c)
{
	return Vector3::Cross(c - a, b - a);
}

/** Advances a scene by half a second. */
static void Simulate(SceneInstance& scene)
{
	for(u32 stepIndex = 0; stepIndex < 30; stepIndex++)
	{
		scene.Update();
		scene.GetPhysicsScene()->FixedUpdate(1.0f / 60.0f);
	}
}

/** Checks if physics of a scene contains a shape that a vertical ray at the provided position hits. */
static bool IsHitFromAbove(const SceneInstance& scene, const Vector3& position)
{
	PhysicsQueryHit hit;
	return scene.GetPhysicsScene()->RayCast(position + Vector3(0.0f, 3.0f, 0.0f), -Vector3::kUnitY, hit, BS_ALL_LAYERS, 3.0f);
}

/** Returns the combined bounds of all colliders of a scene object. */
static const AABox& GetColliderBounds(const HSceneObject& sceneObject)
{
	return sceneObject->GetECSRegistry()->GetComponents<ecs::ColliderBounds>(sceneObject->GetECSEntity()).Bounds;
}

/** Returns all colliders of a scene object. */
static const TInlineArray<Collider*, 1>& GetColliders(const HSceneObject& sceneObject)
{
	return sceneObject->GetECSRegistry()->GetComponents<ecs::ColliderList>(sceneObject->GetECSEntity()).Colliders;
}

/** Checks if a scene object has any of the fragments related to its colliders. */
static bool HasColliderFragments(const ecs::Registry& registry, ecs::Entity entity)
{
	return registry.HasAllOf<ecs::ColliderBounds>(entity) || registry.HasAllOf<ecs::ColliderList>(entity) || registry.HasAllOf<ecs::NavigationDirty>(entity);
}

/** Checks if two boxes are the same, except for a small difference. */
static bool IsSameBox(const AABox& a, const AABox& b)
{
	return Math::ApproxEquals(a.Minimum, b.Minimum, 0.001f) && Math::ApproxEquals(a.Maximum, b.Maximum, 0.001f);
}

/** Checks if navigation around a scene object was reported as out of date since the last call. */
static bool ConsumeNavigationDirty(const HSceneObject& sceneObject)
{
	const bool isDirty = sceneObject->GetECSRegistry()->HasAllOf<ecs::NavigationDirty>(sceneObject->GetECSEntity());
	sceneObject->GetECSRegistry()->RemoveTag<ecs::NavigationDirty>(sceneObject->GetECSEntity());

	return isDirty;
}

/** Returns the volume enclosed by the triangles. Negative if the triangles face inwards. */
static float GetEnclosedVolume(const ColliderTriangles& triangles)
{
	const Vector<Vector3>& vertices = triangles.GetVertices();
	const Vector<u32>& indices = triangles.GetIndices();

	float volume = 0.0f;
	for(u64 index = 0; index < indices.size(); index += 3)
	{
		const Vector3 a = vertices[indices[index]] - vertices[0];
		const Vector3 b = vertices[indices[index + 1]] - vertices[0];
		const Vector3 c = vertices[indices[index + 2]] - vertices[0];
		volume += a.Dot(Vector3::Cross(c, b)) / 6.0f;
	}

	return volume;
}

/** Checks that a ray cast at the front of every triangle hits the collider at the triangle. The collider must be convex. */
static bool AreTrianglesOnSurface(const SceneInstance& scene, const Collider& collider, const ColliderTriangles& triangles, float tolerance)
{
	static constexpr float kRayStartDistance = 5.0f;

	const Vector<Vector3>& vertices = triangles.GetVertices();
	const Vector<u32>& indices = triangles.GetIndices();
	for(u64 index = 0; index < indices.size(); index += 3)
	{
		const Vector3& a = vertices[indices[index]];
		const Vector3& b = vertices[indices[index + 1]];
		const Vector3& c = vertices[indices[index + 2]];

		const Vector3 direction = Vector3::Normalize(GetTriangleDirection(a, b, c));
		const Vector3 rayOrigin = (a + b + c) / 3.0f + direction * kRayStartDistance;

		PhysicsQueryHit colliderHit;
		if(!collider.RayCast(rayOrigin, -direction, colliderHit) || !Math::ApproxEquals(colliderHit.Distance, kRayStartDistance, tolerance))
			return false;

		PhysicsQueryHit sceneHit;
		if(!scene.GetPhysicsScene()->RayCast(rayOrigin, -direction, sceneHit) || !Math::ApproxEquals(sceneHit.Distance, kRayStartDistance, tolerance))
			return false;
	}

	return !indices.empty();
}

/** Creates mesh data of a box with positions and normals, and 32-bit indices. */
static TShared<MeshData> CreateBoxMeshData(const AABox& box)
{
	TInlineArray<VertexElement, 8> vertexElements = { VertexElement(VET_FLOAT3, VES_POSITION), VertexElement(VET_FLOAT3, VES_NORMAL) };

	u32 vertexCount = 0;
	u32 indexCount = 0;
	ShapeMeshes3D::GetNumElementsAaBox(vertexCount, indexCount);

	const TShared<MeshData> meshData = MeshData::Create(vertexCount, indexCount, B3DMakeShared<VertexDescription>(vertexElements));
	ShapeMeshes3D::SolidAaBox(box, meshData, 0, 0);

	return meshData;
}

PhysicsTestSuite::PhysicsTestSuite()
	: TestSuite("PhysicsTestSuite")
{
	B3D_ADD_TEST(PhysicsTestSuite::TestColliderShapeInformation)
	B3D_ADD_TEST(PhysicsTestSuite::TestColliderShapeLifetime)
	B3D_ADD_TEST(PhysicsTestSuite::TestColliderTriangles)
	B3D_ADD_TEST(PhysicsTestSuite::TestColliderTrianglesPlane)
	B3D_ADD_TEST(PhysicsTestSuite::TestColliderTrianglesMeshData)
	B3D_ADD_TEST(PhysicsTestSuite::TestColliderShapeBounds)
	B3D_ADD_TEST(PhysicsTestSuite::TestColliderShapeHash)
	B3D_ADD_TEST(PhysicsTestSuite::TestPhysicsMesh)
	B3D_ADD_TEST(PhysicsTestSuite::TestStaticObstacle)
	B3D_ADD_TEST(PhysicsTestSuite::TestRigidbodyMobility)
	B3D_ADD_TEST(PhysicsTestSuite::TestColliderMobility)
	B3D_ADD_TEST(PhysicsTestSuite::TestCharacterControllerMobility)
	B3D_ADD_TEST(PhysicsTestSuite::TestPhysicsChangesWhileStopped)
	B3D_ADD_TEST(PhysicsTestSuite::TestColliderFragments)
	B3D_ADD_TEST(PhysicsTestSuite::TestColliderFragmentsSceneChange)
	B3D_ADD_TEST(PhysicsTestSuite::TestColliderFragmentsMesh)
	B3D_ADD_TEST(PhysicsTestSuite::TestTriggerFollowsRigidbody)
	B3D_ADD_TEST(PhysicsTestSuite::TestNavigationDirty)
	B3D_ADD_TEST(PhysicsTestSuite::TestNavigationDirtyRigidbody)
	B3D_ADD_TEST(PhysicsTestSuite::TestAffectsNavigationClone)
}

void PhysicsTestSuite::TestColliderShapeInformation()
{
	/** Shape without a physics object, the same as that of the null physics plugin. */
	class TestColliderShape : public ColliderShape
	{
	protected:
		void UpdateTransform() override {}
	};

	for(const TShared<ColliderShape>& shape : { ColliderShape::CreateEmpty(), TShared<ColliderShape>(B3DMakeShared<TestColliderShape>()) })
	{
		B3D_TEST_ASSERT(shape->GetType() == ColliderShapeType::Plane)

		shape->SetShape(BoxColliderShapeInformation(Vector3(1.0f, 2.0f, 3.0f)));
		B3D_TEST_ASSERT(shape->GetType() == ColliderShapeType::Box)
		B3D_TEST_ASSERT(shape->GetBoxShapeInformation().Extents == Vector3(1.0f, 2.0f, 3.0f))

		shape->SetShape(SphereColliderShapeInformation(4.0f));
		B3D_TEST_ASSERT(shape->GetType() == ColliderShapeType::Sphere)
		B3D_TEST_ASSERT(shape->GetSphereShapeInformation().Radius == 4.0f)

		shape->SetShape(CapsuleColliderShapeInformation(5.0f, 6.0f));
		B3D_TEST_ASSERT(shape->GetType() == ColliderShapeType::Capsule)
		B3D_TEST_ASSERT(shape->GetCapsuleShapeInformation().Radius == 5.0f)
		B3D_TEST_ASSERT(shape->GetCapsuleShapeInformation().HalfHeight == 6.0f)

		shape->SetShape(MeshColliderShapeInformation());
		B3D_TEST_ASSERT(shape->GetType() == ColliderShapeType::Mesh)

		ColliderTriangles triangles;
		triangles.AddShape(shape->GetShapeInformation(), shape->GetWorldTransform(), kTestBounds);
		B3D_TEST_ASSERT_MSG(triangles.GetIndices().empty(), "A mesh shape without a mesh has triangles.")

		shape->SetShape(PlaneColliderShapeInformation());
		B3D_TEST_ASSERT(shape->GetType() == ColliderShapeType::Plane)
	}
}

void PhysicsTestSuite::TestColliderShapeLifetime()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestColliderShapeLifetime");

	const HSceneObject sceneObject = scene->CreateSceneObject("Collider");
	sceneObject->SetPosition(Vector3(1.0f, 2.0f, 3.0f));

	const HBoxCollider collider = sceneObject->AddComponent<BoxCollider>();
	collider->SetCenter(Vector3(10.0f, 0.0f, 0.0f));

	const TShared<ColliderShape> shape = collider->GetShapes()[0];
	B3D_TEST_ASSERT(shape->GetParentCollider() == collider.Get())
	B3D_TEST_ASSERT(shape->GetWorldTransform().GetPosition() == Vector3(11.0f, 2.0f, 3.0f))

	sceneObject->Destroy(true);
	B3D_TEST_ASSERT(shape->GetParentCollider() == nullptr)
	B3D_TEST_ASSERT(shape->GetWorldTransform().GetPosition() == Vector3(10.0f, 0.0f, 0.0f))

	scene->Destroy();
}

void PhysicsTestSuite::TestColliderTriangles()
{
	// Collision with a round shape happens at its real surface, which the triangles are a bit inside of
	static constexpr float kFlatTolerance = 0.002f;
	static constexpr float kRoundTolerance = 0.031f;

	const TShared<SceneInstance> scene = SceneInstance::Create("TestColliderTriangles");

	const TShared<MeshData> meshData = CreateBoxMeshData(AABox(Vector3(-0.5f, -1.0f, 0.0f), Vector3(1.0f, 0.5f, 2.0f)));
	const HPhysicsMesh convexMesh = PhysicsMesh::Create(meshData, PhysicsMeshType::Convex);
	const HPhysicsMesh triangleMesh = PhysicsMesh::Create(meshData, PhysicsMeshType::Triangle);

	const Quaternion rotation(Vector3::Normalize(Vector3(1.0f, 2.0f, -0.5f)), Degree(50.0f));
	const Vector3 center(0.5f, 1.0f, -0.25f);

	for(const Vector3& scale : { Vector3::kOne, Vector3(2.0f, 1.5f, 0.5f), Vector3(-2.0f, 1.5f, 0.5f), Vector3(-2.0f, -1.5f, -0.5f) })
	{
		const float volumeScale = Math::Abs(scale.X * scale.Y * scale.Z);
		const float radiusScale = Math::Abs(scale.X);
		const float heightScale = Math::Abs(scale.Y);

		const auto fnCreateSceneObject = [&scene, &rotation, &scale]()
		{
			const HSceneObject sceneObject = scene->CreateSceneObject("Collider");
			sceneObject->SetPosition(Vector3(10.0f, -5.0f, 3.0f));
			sceneObject->SetRotation(rotation);
			sceneObject->SetScale(scale);

			return sceneObject;
		};

		const auto fnTestCollider = [this, &scene](const HCollider& collider, float expectedVolume, float volumeTolerance, float surfaceTolerance)
		{
			const ColliderTriangles triangles = GetColliderTriangles(*collider);
			B3D_TEST_ASSERT_MSG(Math::ApproxEquals(GetEnclosedVolume(triangles), expectedVolume, expectedVolume * volumeTolerance), "Collider triangles don't enclose the expected volume.")
			B3D_TEST_ASSERT_MSG(AreTrianglesOnSurface(*scene, *collider, triangles, surfaceTolerance), "Collider triangles don't match the physics shape.")
		};

		HSceneObject sceneObject = fnCreateSceneObject();
		const HBoxCollider boxCollider = sceneObject->AddComponent<BoxCollider>();
		boxCollider->SetExtents(Vector3(0.5f, 1.0f, 2.0f));
		boxCollider->SetCenter(center);
		fnTestCollider(boxCollider, 8.0f * volumeScale, 0.001f, kFlatTolerance);
		sceneObject->Destroy(true);

		sceneObject = fnCreateSceneObject();
		const HSphereCollider sphereCollider = sceneObject->AddComponent<SphereCollider>();
		sphereCollider->SetRadius(1.5f);
		sphereCollider->SetCenter(center);

		const float sphereRadius = 1.5f * radiusScale;
		fnTestCollider(sphereCollider, 4.0f / 3.0f * Math::kPi * sphereRadius * sphereRadius * sphereRadius, 0.05f, kRoundTolerance);
		sceneObject->Destroy(true);

		sceneObject = fnCreateSceneObject();
		const HCapsuleCollider capsuleCollider = sceneObject->AddComponent<CapsuleCollider>();
		capsuleCollider->SetRadius(0.75f);
		capsuleCollider->SetHalfHeight(2.0f);
		capsuleCollider->SetNormal(Vector3(1.0f, 1.0f, 0.0f));
		capsuleCollider->SetCenter(center);

		const float capsuleRadius = 0.75f * radiusScale;
		const float capsuleVolume = Math::kPi * capsuleRadius * capsuleRadius * (4.0f / 3.0f * capsuleRadius + 4.0f * heightScale);
		fnTestCollider(capsuleCollider, capsuleVolume, 0.05f, kRoundTolerance);
		sceneObject->Destroy(true);

		for(const HPhysicsMesh& mesh : { convexMesh, triangleMesh })
		{
			sceneObject = fnCreateSceneObject();
			const HMeshCollider meshCollider = sceneObject->AddComponent<MeshCollider>();
			meshCollider->SetMesh(mesh);
			fnTestCollider(meshCollider, 4.5f * volumeScale, 0.001f, kFlatTolerance);
			sceneObject->Destroy(true);
		}
	}

	scene->Destroy();
}

void PhysicsTestSuite::TestColliderTrianglesPlane()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestColliderTrianglesPlane");
	const HSceneObject sceneObject = scene->CreateSceneObject("Collider");
	const HPlaneCollider planeCollider = sceneObject->AddComponent<PlaneCollider>();

	const AABox bounds(Vector3(-10.0f, -2.0f, 5.0f), Vector3(20.0f, 6.0f, 15.0f));

	const auto fnTestPlane = [this, &scene, &planeCollider, &bounds](const Vector3& normal, float distance, float expectedArea)
	{
		planeCollider->SetNormal(normal);
		planeCollider->SetDistance(distance);

		const ColliderTriangles triangles = GetColliderTriangles(*planeCollider, bounds);
		const Vector<Vector3>& vertices = triangles.GetVertices();
		const Vector<u32>& indices = triangles.GetIndices();

		const Vector3 unitNormal = Vector3::Normalize(normal);
		float area = 0.0f;
		for(u64 index = 0; index < indices.size(); index += 3)
			area += GetTriangleDirection(vertices[indices[index]], vertices[indices[index + 1]], vertices[indices[index + 2]]).Dot(unitNormal) * 0.5f;

		B3D_TEST_ASSERT_MSG(Math::ApproxEquals(area, expectedArea, expectedArea * 0.001f + 0.001f), "Plane triangles don't cover the bounds, or face the wrong way.")

		for(const Vector3& vertex : vertices)
		{
			B3D_TEST_ASSERT_MSG(Math::ApproxEquals(vertex.Dot(unitNormal), distance, 0.001f), "Plane triangles aren't on the plane.")
			B3D_TEST_ASSERT_MSG(bounds.Contains(vertex, 0.001f), "Plane triangles are outside of the bounds.")
		}

		if(expectedArea > 0.0f)
			B3D_TEST_ASSERT_MSG(AreTrianglesOnSurface(*scene, *planeCollider, triangles, 0.002f), "Plane triangles don't match the physics shape.")
	};

	fnTestPlane(Vector3::kUnitY, 1.0f, 300.0f);
	fnTestPlane(-Vector3::kUnitY, 1.0f, 300.0f);
	fnTestPlane(Vector3::kUnitX, 3.0f, 80.0f);
	fnTestPlane(-Vector3::kUnitZ, -10.0f, 240.0f);

	// Slanted plane x + y = 3, cut at both the bottom and the top of the bounds
	fnTestPlane(Vector3(1.0f, 1.0f, 0.0f), 3.0f / std::sqrt(2.0f), 80.0f * std::sqrt(2.0f));

	// Outside of the bounds
	fnTestPlane(Vector3::kUnitY, 7.0f, 0.0f);
	fnTestPlane(Vector3::kUnitY, -3.0f, 0.0f);

	// Plane x + y + z = 13 crosses the axes 20 units from the minimum of the bounds, which extend 8 units along Y and 10 along Z
	const float fullTriangleArea = std::sqrt(3.0f) / 2.0f * 20.0f * 20.0f;
	const float topTriangleArea = std::sqrt(3.0f) / 2.0f * 12.0f * 12.0f;
	const float sideTriangleArea = std::sqrt(3.0f) / 2.0f * 10.0f * 10.0f;
	const float overlapTriangleArea = std::sqrt(3.0f) / 2.0f * 2.0f * 2.0f;
	fnTestPlane(Vector3::kOne, 13.0f / std::sqrt(3.0f), fullTriangleArea - topTriangleArea - sideTriangleArea + overlapTriangleArea);

	scene->Destroy();
}

void PhysicsTestSuite::TestColliderTrianglesMeshData()
{
	TInlineArray<VertexElement, 8> vertexElements = { VertexElement(VET_FLOAT2, VES_TEXCOORD), VertexElement(VET_FLOAT3, VES_POSITION) };
	const TShared<MeshData> meshData = MeshData::Create(3, 3, B3DMakeShared<VertexDescription>(vertexElements), IT_16BIT);

	const Vector3 positions[] = { Vector3(0.0f, 0.0f, 0.0f), Vector3(1.0f, 0.0f, 0.0f), Vector3(0.0f, 1.0f, 0.0f) };
	auto positionIterator = meshData->GetVec3DataIter(VES_POSITION);
	for(const Vector3& position : positions)
		positionIterator.AddValue(position);

	u16* const indices = meshData->GetIndices16();
	indices[0] = 0;
	indices[1] = 2;
	indices[2] = 1;

	// Added twice, to verify that indices of the second mesh are relative to its own vertices
	ColliderTriangles triangles;
	triangles.AddMesh(*meshData, Transform::kIdentity);
	triangles.AddMesh(*meshData, Transform(Vector3(5.0f, 0.0f, 0.0f), Quaternion::kIdentity, Vector3(-2.0f, 1.0f, 1.0f)));

	B3D_TEST_ASSERT((triangles.GetIndices() == Vector<u32>{ 0, 2, 1, 3, 4, 5 }))
	B3D_TEST_ASSERT(triangles.GetVertices().size() == 6)
	B3D_TEST_ASSERT(triangles.GetVertices()[2] == Vector3(0.0f, 1.0f, 0.0f))
	B3D_TEST_ASSERT(triangles.GetVertices()[4] == Vector3(3.0f, 0.0f, 0.0f))

	Vector<Vector3> releasedVertices;
	Vector<u32> releasedIndices;
	triangles.Release(releasedVertices, releasedIndices);
	B3D_TEST_ASSERT(releasedVertices.size() == 6 && (releasedIndices == Vector<u32>{ 0, 2, 1, 3, 4, 5 }))
	B3D_TEST_ASSERT(triangles.GetVertices().empty() && triangles.GetIndices().empty())

	triangles.AddMesh(*meshData, Transform::kIdentity);
	triangles.Clear();
	B3D_TEST_ASSERT(triangles.GetVertices().empty() && triangles.GetIndices().empty())
}

void PhysicsTestSuite::TestColliderShapeBounds()
{
	const AABox meshBounds(Vector3(-1.0f, -0.5f, -2.0f), Vector3(3.0f, 1.0f, 2.0f));
	const HPhysicsMesh convexMesh = PhysicsMesh::Create(CreateBoxMeshData(meshBounds), PhysicsMeshType::Convex);
	const HPhysicsMesh triangleMesh = PhysicsMesh::Create(CreateBoxMeshData(meshBounds), PhysicsMeshType::Triangle);

	const ColliderShapeInformation shapes[] = {
		BoxColliderShapeInformation(Vector3(1.0f, 2.0f, 3.0f)),
		SphereColliderShapeInformation(1.5f),
		CapsuleColliderShapeInformation(0.5f, 2.0f),
		MeshColliderShapeInformation(convexMesh),
		MeshColliderShapeInformation(triangleMesh)
	};

	const Transform transforms[] = {
		Transform::kIdentity,
		Transform(Vector3(10.0f, -5.0f, 3.0f), Quaternion(Vector3::Normalize(Vector3(1.0f, 2.0f, 3.0f)), Degree(50.0f)), Vector3::kOne),
		Transform(Vector3(-3.0f, 1.0f, 7.0f), Quaternion(Vector3::kUnitX, Degree(120.0f)), Vector3(-2.0f, 0.5f, 3.0f))
	};

	for(const ColliderShapeInformation& shape : shapes)
	{
		for(const Transform& transform : transforms)
		{
			ColliderTriangles triangles;
			triangles.AddShape(shape, transform, kTestBounds);

			AABox triangleBounds(triangles.GetVertices()[0], triangles.GetVertices()[0]);
			for(const Vector3& vertex : triangles.GetVertices())
				triangleBounds.Merge(vertex);

			// Triangles of round shapes are slightly inside of the shape
			static constexpr float kTolerance = 0.1f;
			const AABox bounds = shape.CalculateBounds(transform);
			for(u32 axis = 0; axis < 3; axis++)
			{
				B3D_TEST_ASSERT(bounds.Minimum[axis] <= triangleBounds.Minimum[axis] + 0.001f && bounds.Minimum[axis] >= triangleBounds.Minimum[axis] - kTolerance)
				B3D_TEST_ASSERT(bounds.Maximum[axis] >= triangleBounds.Maximum[axis] - 0.001f && bounds.Maximum[axis] <= triangleBounds.Maximum[axis] + kTolerance)
			}
		}
	}

	B3D_TEST_ASSERT(ColliderShapeInformation(PlaneColliderShapeInformation()).CalculateBounds(Transform::kIdentity).Contains(Vector3(1e20f, -1e20f, 1e20f)))
}

void PhysicsTestSuite::TestColliderShapeHash()
{
	const ColliderShapeInformation shapes[] = {
		PlaneColliderShapeInformation(),
		BoxColliderShapeInformation(Vector3(1.0f, 2.0f, 3.0f)),
		BoxColliderShapeInformation(Vector3(1.0f, 2.0f, 3.1f)),
		SphereColliderShapeInformation(1.0f),
		SphereColliderShapeInformation(1.1f),
		CapsuleColliderShapeInformation(0.5f, 2.0f),
		CapsuleColliderShapeInformation(2.0f, 0.5f),
		MeshColliderShapeInformation()
	};

	Set<u64> hashes;
	for(const ColliderShapeInformation& shape : shapes)
	{
		B3D_TEST_ASSERT(hashes.insert(shape.GenerateHash()).second)
		B3D_TEST_ASSERT(ColliderShapeInformation(shape).GenerateHash() == shape.GenerateHash())
	}
}

void PhysicsTestSuite::TestPhysicsMesh()
{
	const AABox bounds(Vector3(-1.0f, -0.5f, -2.0f), Vector3(3.0f, 1.0f, 2.0f));
	const AABox otherBounds(Vector3(-1.0f, -0.5f, -2.0f), Vector3(3.0f, 1.0f, 2.1f));

	Set<u64> contentHashes;
	for(const PhysicsMeshType type : { PhysicsMeshType::Convex, PhysicsMeshType::Triangle })
	{
		const HPhysicsMesh mesh = PhysicsMesh::Create(CreateBoxMeshData(bounds), type);
		B3D_TEST_ASSERT(mesh->GetContentHash() == PhysicsMesh::Create(CreateBoxMeshData(bounds), type)->GetContentHash())
		B3D_TEST_ASSERT(contentHashes.insert(mesh->GetContentHash()).second)
		B3D_TEST_ASSERT(contentHashes.insert(PhysicsMesh::Create(CreateBoxMeshData(otherBounds), type)->GetContentHash()).second)

		const TShared<MemoryDataStream> stream = B3DMakeShared<MemoryDataStream>();
		BinarySerializer serializer;
		serializer.Encode(mesh.Get(), stream, BinarySerializerFlag::None);
		stream->Seek(0);

		const TShared<PhysicsMesh> loadedMesh = B3DRTTICast<PhysicsMesh>(serializer.Decode(stream, (u32)stream->Size()));
		B3D_TEST_ASSERT(loadedMesh->GetType() == type)
		B3D_TEST_ASSERT(loadedMesh->GetContentHash() == mesh->GetContentHash())

		for(const AABox& meshBounds : { mesh->GetBounds(), loadedMesh->GetBounds() })
		{
			B3D_TEST_ASSERT(Math::ApproxEquals(meshBounds.Minimum, bounds.Minimum, 0.01f))
			B3D_TEST_ASSERT(Math::ApproxEquals(meshBounds.Maximum, bounds.Maximum, 0.01f))
		}

		const HPhysicsMesh emptyMesh = PhysicsMesh::Create(nullptr, type);
		B3D_TEST_ASSERT(emptyMesh->GetMeshData()->GetVertexCount() == 0)
		B3D_TEST_ASSERT(emptyMesh->GetBounds().GetSize() == Vector3::kZero)
	}
}

void PhysicsTestSuite::TestStaticObstacle()
{
	for(const ComponentState componentState : { ComponentState::Running, ComponentState::Stopped })
	{
		const TShared<SceneInstance> scene = SceneInstance::Create("TestStaticObstacle");
		scene->SetComponentState(componentState);

		const HSceneObject parentSceneObject = scene->CreateSceneObject("Parent");
		const HSceneObject sceneObject = scene->CreateSceneObject("Collider");
		sceneObject->SetParent(parentSceneObject);
		parentSceneObject->SetMobility(ObjectMobility::Movable);
		sceneObject->SetMobility(ObjectMobility::Movable);

		const HBoxCollider collider = sceneObject->AddComponent<BoxCollider>();
		B3D_TEST_ASSERT(collider->IsStaticObstacle())

		collider->SetIsTrigger(true);
		B3D_TEST_ASSERT(!collider->IsStaticObstacle())
		collider->SetIsTrigger(false);
		B3D_TEST_ASSERT(collider->IsStaticObstacle())

		collider->SetEnabled(false);
		B3D_TEST_ASSERT(!collider->IsStaticObstacle())
		collider->SetEnabled(true);
		B3D_TEST_ASSERT(collider->IsStaticObstacle())

		parentSceneObject->SetActive(false);
		B3D_TEST_ASSERT(!collider->IsStaticObstacle())
		parentSceneObject->SetActive(true);
		B3D_TEST_ASSERT(collider->IsStaticObstacle())

		// Added after the collider, which a stopped scene doesn't notify the collider about
		const HRigidbody rigidbody = parentSceneObject->AddComponent<Rigidbody>();
		B3D_TEST_ASSERT(!collider->IsStaticObstacle())
		rigidbody->SetEnabled(false);
		B3D_TEST_ASSERT(collider->IsStaticObstacle())
		rigidbody->SetEnabled(true);
		B3D_TEST_ASSERT(!collider->IsStaticObstacle())

		// Non-kinematic rigidbodies don't accept planes, but still move them
		const HPlaneCollider planeCollider = sceneObject->AddComponent<PlaneCollider>();
		B3D_TEST_ASSERT(planeCollider->GetRigidbody() == nullptr)
		B3D_TEST_ASSERT(!planeCollider->IsStaticObstacle())

		// The rigidbody can only move objects that are movable
		sceneObject->SetMobility(ObjectMobility::Static);
		B3D_TEST_ASSERT(collider->IsStaticObstacle())
		B3D_TEST_ASSERT(planeCollider->IsStaticObstacle())
		sceneObject->SetMobility(ObjectMobility::Movable);
		B3D_TEST_ASSERT(!collider->IsStaticObstacle())
		{
			LoggingScope logScope(*this);
			if(componentState == ComponentState::Running)
				logScope.ExpectWarning("Rigidbody on scene object 'Parent' has no effect");

			parentSceneObject->SetMobility(ObjectMobility::Static);
		}

		B3D_TEST_ASSERT(collider->IsStaticObstacle())
		parentSceneObject->SetMobility(ObjectMobility::Movable);
		B3D_TEST_ASSERT(!collider->IsStaticObstacle())

		sceneObject->SetParent(scene->GetRoot());
		B3D_TEST_ASSERT(collider->IsStaticObstacle())
		B3D_TEST_ASSERT(planeCollider->IsStaticObstacle())

		scene->Destroy();
	}
}

void PhysicsTestSuite::TestRigidbodyMobility()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestRigidbodyMobility");
	LoggingScope logScope(*this);
	logScope.ExpectWarning("Rigidbody on scene object 'StaticRigidbody' has no effect");
#if B3D_BUILD_TYPE_DEVELOPMENT
	logScope.ExpectWarning("Cannot move scene object 'StaticRigidbody'");
#endif

	const Vector3 position(5.0f, 10.0f, 0.0f);
	const HSceneObject sceneObject = scene->CreateSceneObject("StaticRigidbody");
	sceneObject->SetPosition(position);
	const HBoxCollider collider = sceneObject->AddComponent<BoxCollider>();
	const HRigidbody rigidbody = sceneObject->AddComponent<Rigidbody>();

	const HSceneObject jointSceneObject = scene->CreateSceneObject("Joint");
	const HFixedJoint joint = jointSceneObject->AddComponent<FixedJoint>();
	joint->SetBody(JointBody::Target, rigidbody);
	Simulate(*scene);

	const auto fnUseRigidbody = [&rigidbody, &position]()
	{
		rigidbody->AddForce(Vector3(100.0f, 0.0f, 0.0f), ForceMode::Velocity);
		rigidbody->AddTorque(Vector3(100.0f, 0.0f, 0.0f), ForceMode::Velocity);
		rigidbody->AddForceAtPoint(Vector3(100.0f, 0.0f, 0.0f), position, PointForceMode::Impulse);
		rigidbody->Sleep();
		rigidbody->WakeUp();
		rigidbody->SetIsKinematic(true);
		rigidbody->Move(Vector3::kZero);
		rigidbody->Rotate(Quaternion(Degree(0), Degree(90), Degree(0)));
		rigidbody->SetIsKinematic(false);
	};
	fnUseRigidbody();
	B3D_TEST_ASSERT(rigidbody->IsSleeping())

	Simulate(*scene);
	B3D_TEST_ASSERT(sceneObject->GetTransform().GetPosition() == position)
	B3D_TEST_ASSERT(collider->GetRigidbody() == nullptr)
	B3D_TEST_ASSERT(IsHitFromAbove(*scene, position))

	// Falls down once it's allowed to move
	jointSceneObject->Destroy(true);
	sceneObject->SetMobility(ObjectMobility::Movable);
	B3D_TEST_ASSERT(collider->GetRigidbody() == rigidbody)
	Simulate(*scene);
	const Vector3 movedPosition = sceneObject->GetTransform().GetPosition();
	B3D_TEST_ASSERT(movedPosition.Y < position.Y - 0.5f)

	// Stops in place, with the collider at the same position
	sceneObject->SetMobility(ObjectMobility::Static);
	B3D_TEST_ASSERT(collider->GetRigidbody() == nullptr)
	fnUseRigidbody();
	Simulate(*scene);
	B3D_TEST_ASSERT(sceneObject->GetTransform().GetPosition() == movedPosition)
	B3D_TEST_ASSERT(IsHitFromAbove(*scene, movedPosition))
	B3D_TEST_ASSERT(!IsHitFromAbove(*scene, position))

	scene->Destroy();
}

void PhysicsTestSuite::TestColliderMobility()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestColliderMobility");

	const Vector3 position(0.0f, 20.0f, 0.0f);
	const HSceneObject bodySceneObject = scene->CreateSceneObject("Body");
	bodySceneObject->SetMobility(ObjectMobility::Movable);
	bodySceneObject->SetPosition(position);
	bodySceneObject->AddComponent<SphereCollider>();
	const HRigidbody rigidbody = bodySceneObject->AddComponent<Rigidbody>();

	const Vector3 childPosition = position + Vector3(5.0f, 0.0f, 0.0f);
	const HSceneObject childSceneObject = scene->CreateSceneObject("Child");
	childSceneObject->SetParent(bodySceneObject);
	childSceneObject->SetWorldPosition(childPosition);
	const HBoxCollider collider = childSceneObject->AddComponent<BoxCollider>();
	B3D_TEST_ASSERT(collider->GetRigidbody() == nullptr)

	// Stays in place while the rigidbody falls
	{
		LoggingScope logScope(*this);
#if B3D_BUILD_TYPE_DEVELOPMENT
		logScope.ExpectWarning("Scene object 'Child' stays behind");
#endif
		Simulate(*scene);
	}

	B3D_TEST_ASSERT(bodySceneObject->GetTransform().GetPosition().Y < position.Y - 0.5f)
	B3D_TEST_ASSERT(Math::ApproxEquals(childSceneObject->GetTransform().GetPosition(), childPosition, 0.001f))
	B3D_TEST_ASSERT(IsHitFromAbove(*scene, childPosition))

	// Moves with the rigidbody
	childSceneObject->SetMobility(ObjectMobility::Movable);
	B3D_TEST_ASSERT(collider->GetRigidbody() == rigidbody)
	Simulate(*scene);
	B3D_TEST_ASSERT(childSceneObject->GetTransform().GetPosition().Y < childPosition.Y - 0.5f)

	childSceneObject->SetMobility(ObjectMobility::Static);
	B3D_TEST_ASSERT(collider->GetRigidbody() == nullptr)

	// A movable collider can't follow the rigidbody if there is a static object between them
	const HSceneObject grandchildSceneObject = scene->CreateSceneObject("Grandchild");
	grandchildSceneObject->SetMobility(ObjectMobility::Movable);
	grandchildSceneObject->SetParent(childSceneObject);
	const HBoxCollider grandchildCollider = grandchildSceneObject->AddComponent<BoxCollider>();
	B3D_TEST_ASSERT(grandchildCollider->GetRigidbody() == nullptr)

	childSceneObject->SetMobility(ObjectMobility::Movable);
	B3D_TEST_ASSERT(grandchildCollider->GetRigidbody() == rigidbody)
	childSceneObject->SetMobility(ObjectMobility::Static);
	B3D_TEST_ASSERT(grandchildCollider->GetRigidbody() == nullptr)

	scene->Destroy();
}

void PhysicsTestSuite::TestCharacterControllerMobility()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestCharacterControllerMobility");

	const HSceneObject sceneObject = scene->CreateSceneObject("Character");
	const HCharacterController controller = sceneObject->AddComponent<CharacterController>();
	scene->Update();

	const Vector3 footPosition = controller->GetFootPosition();
	{
		LoggingScope logScope(*this);
		logScope.ExpectWarning("Cannot move the CharacterController on scene object 'Character'");
		controller->Move(Vector3(1.0f, 0.0f, 0.0f));
		controller->SetFootPosition(Vector3(5.0f, 0.0f, 0.0f));
	}

	B3D_TEST_ASSERT(sceneObject->GetTransform().GetPosition() == Vector3::kZero)
	B3D_TEST_ASSERT(controller->GetFootPosition() == footPosition)

	sceneObject->SetMobility(ObjectMobility::Movable);
	controller->Move(Vector3(1.0f, 0.0f, 0.0f));
	B3D_TEST_ASSERT(Math::ApproxEquals(sceneObject->GetTransform().GetPosition(), Vector3(1.0f, 0.0f, 0.0f), 0.001f))

	scene->Destroy();
}

void PhysicsTestSuite::TestPhysicsChangesWhileStopped()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestPhysicsChangesWhileStopped");
	LoggingScope logScope(*this);
	logScope.ExpectWarning("Rigidbody on scene object 'Body' has no effect");

	const HSceneObject colliderSceneObject = scene->CreateSceneObject("Collider");
	colliderSceneObject->AddComponent<BoxCollider>();

	const HSceneObject bodySceneObject = scene->CreateSceneObject("Body");
	const HBoxCollider bodyCollider = bodySceneObject->AddComponent<BoxCollider>();
	const HRigidbody rigidbody = bodySceneObject->AddComponent<Rigidbody>();
	bodySceneObject->SetPosition(Vector3(-20.0f, 0.0f, 0.0f));
	scene->Update();

	scene->SetComponentState(ComponentState::Stopped);
	colliderSceneObject->SetPosition(Vector3(20.0f, 0.0f, 0.0f));
	bodySceneObject->SetPosition(Vector3(0.0f, 50.0f, 0.0f));
	bodySceneObject->SetMobility(ObjectMobility::Movable);
	scene->SetComponentState(ComponentState::Running);

	B3D_TEST_ASSERT(IsHitFromAbove(*scene, Vector3(20.0f, 0.0f, 0.0f)))
	B3D_TEST_ASSERT(!IsHitFromAbove(*scene, Vector3::kZero))
	B3D_TEST_ASSERT(bodyCollider->GetRigidbody() == rigidbody)

	Simulate(*scene);
	const Vector3 position = bodySceneObject->GetTransform().GetPosition();
	B3D_TEST_ASSERT(position.Y < 49.5f && position.Y > 30.0f)

	// And back
	scene->SetComponentState(ComponentState::Stopped);
	bodySceneObject->SetMobility(ObjectMobility::Static);
	scene->SetComponentState(ComponentState::Running);
	B3D_TEST_ASSERT(bodyCollider->GetRigidbody() == nullptr)
	Simulate(*scene);
	B3D_TEST_ASSERT(bodySceneObject->GetTransform().GetPosition() == position)
	B3D_TEST_ASSERT(IsHitFromAbove(*scene, position))

	// The collider becomes static if the rigidbody it was attached to is removed
	scene->SetComponentState(ComponentState::Stopped);
	bodySceneObject->SetMobility(ObjectMobility::Movable);
	B3D_TEST_ASSERT(bodyCollider->GetRigidbody() == rigidbody)
	rigidbody->Destroy(true);
	B3D_TEST_ASSERT(bodyCollider->GetRigidbody() == nullptr)
	scene->SetComponentState(ComponentState::Running);
	Simulate(*scene);
	B3D_TEST_ASSERT(bodySceneObject->GetTransform().GetPosition() == position)
	B3D_TEST_ASSERT(IsHitFromAbove(*scene, position))

	scene->Destroy();
}

void PhysicsTestSuite::TestColliderFragments()
{
	for(const ComponentState componentState : { ComponentState::Running, ComponentState::Stopped })
	{
		const TShared<SceneInstance> scene = SceneInstance::Create("TestColliderFragments");
		scene->SetComponentState(componentState);

		u32 removedCount = 0;
		auto removedEvent = scene->GetECSRegistry().OnComponentRemoved<ecs::ColliderBounds>().Connect([&removedCount](ecs::Entity) { removedCount++; });

		const HSceneObject sceneObject = scene->CreateSceneObject("Colliders");
		B3D_TEST_ASSERT(!HasColliderFragments(scene->GetECSRegistry(), sceneObject->GetECSEntity()))

		const HBoxCollider first = sceneObject->AddComponent<BoxCollider>();
		first->SetExtents(Vector3(1.0f, 1.0f, 1.0f));
		B3D_TEST_ASSERT(GetColliders(sceneObject).Size() == 1 && GetColliders(sceneObject)[0] == first.Get())
		B3D_TEST_ASSERT(IsSameBox(GetColliderBounds(sceneObject), AABox(Vector3(-1.0f, -1.0f, -1.0f), Vector3(1.0f, 1.0f, 1.0f))))

		const HBoxCollider second = sceneObject->AddComponent<BoxCollider>();
		second->SetExtents(Vector3(1.0f, 1.0f, 1.0f));
		second->SetCenter(Vector3(10.0f, 0.0f, 0.0f));
		const HSphereCollider third = sceneObject->AddComponent<SphereCollider>();
		third->SetRadius(2.0f);
		third->SetCenter(Vector3(0.0f, 20.0f, 0.0f));
		B3D_TEST_ASSERT(GetColliders(sceneObject).Size() == 3)
		B3D_TEST_ASSERT(IsSameBox(GetColliderBounds(sceneObject), AABox(Vector3(-2.0f, -1.0f, -2.0f), Vector3(11.0f, 22.0f, 2.0f))))

		// Triggers and disabled colliders are included
		second->SetIsTrigger(true);
		third->SetEnabled(false);
		sceneObject->SetPosition(Vector3(100.0f, 0.0f, 0.0f));
		B3D_TEST_ASSERT(GetColliders(sceneObject).Size() == 3)
		B3D_TEST_ASSERT(IsSameBox(GetColliderBounds(sceneObject), AABox(Vector3(98.0f, -1.0f, -2.0f), Vector3(111.0f, 22.0f, 2.0f))))

		// Shapes can also be changed directly
		third->GetShapes()[0]->SetPosition(Vector3(0.0f, 30.0f, 0.0f));
		B3D_TEST_ASSERT(IsSameBox(GetColliderBounds(sceneObject), AABox(Vector3(98.0f, -1.0f, -2.0f), Vector3(111.0f, 32.0f, 2.0f))))

		// The bounds also follow the object after the collider that was added first is removed
		first->Destroy(true);
		B3D_TEST_ASSERT(GetColliders(sceneObject).Size() == 2)
		sceneObject->SetPosition(Vector3::kZero);
		B3D_TEST_ASSERT(IsSameBox(GetColliderBounds(sceneObject), AABox(Vector3(-2.0f, -1.0f, -2.0f), Vector3(11.0f, 32.0f, 2.0f))))

		third->Destroy(true);
		B3D_TEST_ASSERT(GetColliders(sceneObject).Size() == 1 && GetColliders(sceneObject)[0] == second.Get())
		B3D_TEST_ASSERT(IsSameBox(GetColliderBounds(sceneObject), AABox(Vector3(9.0f, -1.0f, -1.0f), Vector3(11.0f, 1.0f, 1.0f))))
		B3D_TEST_ASSERT(removedCount == 0)

		second->Destroy(true);
		B3D_TEST_ASSERT(!HasColliderFragments(scene->GetECSRegistry(), sceneObject->GetECSEntity()))
		B3D_TEST_ASSERT(removedCount == 1)

		sceneObject->AddComponent<BoxCollider>();
		sceneObject->AddComponent<BoxCollider>();
		sceneObject->Destroy(true);
		B3D_TEST_ASSERT(removedCount == 2)

		removedEvent.Disconnect();
		scene->Destroy();
	}
}

void PhysicsTestSuite::TestColliderFragmentsSceneChange()
{
	const TShared<SceneInstance> oldScene = SceneInstance::Create("TestColliderFragmentsOld");
	const TShared<SceneInstance> newScene = SceneInstance::Create("TestColliderFragmentsNew");

	u32 removedCount = 0;
	auto removedEvent = oldScene->GetECSRegistry().OnComponentRemoved<ecs::ColliderBounds>().Connect([&removedCount](ecs::Entity) { removedCount++; });

	const HSceneObject movableSceneObject = oldScene->CreateSceneObject("Movable");
	movableSceneObject->SetMobility(ObjectMobility::Movable);
	movableSceneObject->AddComponent<BoxCollider>();
	movableSceneObject->AddComponent<SphereCollider>();
	const HSceneObject staticSceneObject = oldScene->CreateSceneObject("Static");
	staticSceneObject->AddComponent<BoxCollider>();

	const AABox bounds = GetColliderBounds(movableSceneObject);
	ConsumeNavigationDirty(movableSceneObject);

	movableSceneObject->SetParent(newScene->GetRoot());
	staticSceneObject->SetParent(newScene->GetRoot());
	B3D_TEST_ASSERT(movableSceneObject->GetECSRegistry() == &newScene->GetECSRegistry())
	B3D_TEST_ASSERT(removedCount == 2)
	B3D_TEST_ASSERT(GetColliders(movableSceneObject).Size() == 2)
	B3D_TEST_ASSERT(GetColliders(staticSceneObject).Size() == 1)
	B3D_TEST_ASSERT(IsSameBox(GetColliderBounds(movableSceneObject), bounds))
	B3D_TEST_ASSERT(ConsumeNavigationDirty(movableSceneObject))
	B3D_TEST_ASSERT(!ConsumeNavigationDirty(staticSceneObject))

	movableSceneObject->SetPosition(Vector3(5.0f, 0.0f, 0.0f));
	B3D_TEST_ASSERT(IsSameBox(GetColliderBounds(movableSceneObject), AABox(bounds.Minimum + Vector3(5.0f, 0.0f, 0.0f), bounds.Maximum + Vector3(5.0f, 0.0f, 0.0f))))

	removedEvent.Disconnect();
	oldScene->Destroy();
	newScene->Destroy();
}

void PhysicsTestSuite::TestColliderFragmentsMesh()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestColliderFragmentsMesh");

	const HSceneObject sceneObject = scene->CreateSceneObject("Mesh");
	sceneObject->SetPosition(Vector3(10.0f, 0.0f, 0.0f));
	const HMeshCollider collider = sceneObject->AddComponent<MeshCollider>();
	B3D_TEST_ASSERT(GetColliderBounds(sceneObject).Minimum.X > GetColliderBounds(sceneObject).Maximum.X)
	B3D_TEST_ASSERT(!GetColliderBounds(sceneObject).Intersects(kTestBounds))

	const AABox meshBounds(Vector3(-1.0f, -2.0f, -3.0f), Vector3(1.0f, 2.0f, 3.0f));
	collider->SetMesh(PhysicsMesh::Create(CreateBoxMeshData(meshBounds), PhysicsMeshType::Triangle));
	const AABox& bounds = GetColliderBounds(sceneObject);
	B3D_TEST_ASSERT(Math::ApproxEquals(bounds.Minimum, Vector3(9.0f, -2.0f, -3.0f), 0.01f) && Math::ApproxEquals(bounds.Maximum, Vector3(11.0f, 2.0f, 3.0f), 0.01f))

	collider->SetMesh(HPhysicsMesh());
	B3D_TEST_ASSERT(!GetColliderBounds(sceneObject).Intersects(kTestBounds))

	scene->Destroy();
}

void PhysicsTestSuite::TestTriggerFollowsRigidbody()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestTriggerFollowsRigidbody");

	const HSceneObject body = scene->CreateSceneObject("Body");
	body->SetMobility(ObjectMobility::Movable);
	body->AddComponent<Rigidbody>();

	const HSceneObject triggerSceneObject = scene->CreateSceneObject("Trigger");
	triggerSceneObject->SetMobility(ObjectMobility::Movable);
	triggerSceneObject->SetParent(body);
	const HBoxCollider trigger = triggerSceneObject->AddComponent<BoxCollider>();
	trigger->SetIsTrigger(true);
	B3D_TEST_ASSERT(trigger->GetRigidbody() == nullptr)

	Simulate(*scene);
	B3D_TEST_ASSERT(triggerSceneObject->GetTransform().GetPosition().Y < -0.5f)
	B3D_TEST_ASSERT(IsSameBox(GetColliderBounds(triggerSceneObject), trigger->GetShapes()[0]->GetShapeInformation().CalculateBounds(triggerSceneObject->GetTransform())))

	// Bounds must also be right if the first collider is attached to the rigidbody
	const HBoxCollider attachedCollider = body->AddComponent<BoxCollider>();
	const HBoxCollider secondTrigger = body->AddComponent<BoxCollider>();
	secondTrigger->SetIsTrigger(true);
	B3D_TEST_ASSERT(attachedCollider->GetRigidbody() != nullptr && GetColliders(body)[0] == attachedCollider.Get())

	Simulate(*scene);
	B3D_TEST_ASSERT(IsSameBox(GetColliderBounds(body), secondTrigger->GetShapes()[0]->GetShapeInformation().CalculateBounds(body->GetTransform())))

	scene->Destroy();
}

void PhysicsTestSuite::TestNavigationDirty()
{
	for(const ObjectMobility mobility : { ObjectMobility::Movable, ObjectMobility::Immovable, ObjectMobility::Static })
	{
		const bool isMovable = mobility == ObjectMobility::Movable;
		const TShared<SceneInstance> scene = SceneInstance::Create("TestNavigationDirty");

		const HSceneObject sceneObject = scene->CreateSceneObject("Collider");
		sceneObject->SetMobility(mobility);
		const HBoxCollider collider = sceneObject->AddComponent<BoxCollider>();
		B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject) == isMovable)

		// Changes that affect navigation
		if(isMovable)
		{
			sceneObject->SetPosition(Vector3(5.0f, 0.0f, 0.0f));
			B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject))
		}

		collider->SetExtents(Vector3(3.0f, 3.0f, 3.0f));
		B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject) == isMovable)
		collider->GetShapes()[0]->SetRotation(Quaternion(Degree(45.0f), Degree(0.0f), Degree(0.0f)));
		B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject) == isMovable)
		collider->SetEnabled(false);
		B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject) == isMovable)
		collider->SetEnabled(true);
		B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject) == isMovable)

		const HBoxCollider otherCollider = sceneObject->AddComponent<BoxCollider>();
		B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject) == isMovable)
		otherCollider->Destroy(true);
		B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject) == isMovable)

		collider->SetIsTrigger(true);
		B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject) == isMovable)
		collider->SetExtents(Vector3(2.0f, 2.0f, 2.0f));
		B3D_TEST_ASSERT(!ConsumeNavigationDirty(sceneObject))
		collider->SetIsTrigger(false);
		B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject) == isMovable)

		collider->SetAffectsNavigation(false);
		B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject) == isMovable)
		collider->SetExtents(Vector3(1.0f, 1.0f, 1.0f));
		B3D_TEST_ASSERT(!ConsumeNavigationDirty(sceneObject))
		collider->SetAffectsNavigation(true);
		B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject) == isMovable)

		// Changes that don't
		collider->SetMass(5.0f);
		collider->SetAffectsNavigation(true);
		B3D_TEST_ASSERT(!ConsumeNavigationDirty(sceneObject))

		collider->SetEnabled(false);
		ConsumeNavigationDirty(sceneObject);
		collider->SetExtents(Vector3(2.0f, 2.0f, 2.0f));
		B3D_TEST_ASSERT(!ConsumeNavigationDirty(sceneObject))
		collider->SetEnabled(true);
		ConsumeNavigationDirty(sceneObject);

		// A change that wasn't applied yet isn't lost when the object stops being movable
		sceneObject->SetMobility(ObjectMobility::Static);
		B3D_TEST_ASSERT(!ConsumeNavigationDirty(sceneObject))
		sceneObject->SetMobility(ObjectMobility::Movable);
		sceneObject->SetMobility(ObjectMobility::Static);
		B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject))

		scene->Destroy();
	}
}

void PhysicsTestSuite::TestNavigationDirtyRigidbody()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestNavigationDirtyRigidbody");

	const HSceneObject sceneObject = scene->CreateSceneObject("Body");
	sceneObject->SetMobility(ObjectMobility::Movable);
	const HBoxCollider collider = sceneObject->AddComponent<BoxCollider>();
	ConsumeNavigationDirty(sceneObject);

	// No longer an obstacle
	const HRigidbody rigidbody = sceneObject->AddComponent<Rigidbody>();
	B3D_TEST_ASSERT(collider->GetRigidbody() == rigidbody)
	B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject))

	Simulate(*scene);
	B3D_TEST_ASSERT(sceneObject->GetTransform().GetPosition().Y < -0.5f)
	B3D_TEST_ASSERT(!ConsumeNavigationDirty(sceneObject))

	// Stays where it fell
	{
		LoggingScope logScope(*this);
		logScope.ExpectWarning("Rigidbody on scene object 'Body' has no effect");
		sceneObject->SetMobility(ObjectMobility::Static);
	}

	B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject))
	B3D_TEST_ASSERT(IsSameBox(GetColliderBounds(sceneObject), collider->GetShapes()[0]->GetShapeInformation().CalculateBounds(sceneObject->GetTransform())))

	sceneObject->SetMobility(ObjectMobility::Movable);
	Simulate(*scene);
	ConsumeNavigationDirty(sceneObject);
	rigidbody->Destroy(true);
	B3D_TEST_ASSERT(ConsumeNavigationDirty(sceneObject))
	B3D_TEST_ASSERT(IsSameBox(GetColliderBounds(sceneObject), collider->GetShapes()[0]->GetShapeInformation().CalculateBounds(sceneObject->GetTransform())))

	scene->Destroy();
}

void PhysicsTestSuite::TestAffectsNavigationClone()
{
	const TShared<SceneInstance> scene = SceneInstance::Create("TestAffectsNavigationClone");

	const HSceneObject sceneObject = scene->CreateSceneObject("Collider");
	const HBoxCollider collider = sceneObject->AddComponent<BoxCollider>();
	B3D_TEST_ASSERT(collider->GetAffectsNavigation())

	collider->SetAffectsNavigation(false);
	B3D_TEST_ASSERT(!sceneObject->Clone()->GetComponent<BoxCollider>()->GetAffectsNavigation())

	scene->Destroy();
}
