---
title: Advanced meshes
---

In this chapter we'll learn how to create meshes manually and populate them with data.

# Creating a mesh
To create a mesh call @b3d::Mesh::Create or one of its overloads. You'll need to populate the @b3d::MeshCreateInformation structure and pass it as a parameter. For an empty mesh, provide the following fields.
 - @b3d::MeshCreateInformation::VertexCount - Number of vertices in the mesh
 - @b3d::MeshCreateInformation::IndexCount - Number of indices in the mesh
 - @b3d::MeshCreateInformation::VertexDescription - Structure of type @b3d::VertexDescription that describes what kind of data does each individual vertex contains, which we'll discuss in detail later.

If you already have geometry, pass it as the second argument to **Mesh::Create(meshCreateInformation, meshData)**. The mesh takes its vertex layout, vertex count, index count and index type from the data.

Optionally you can also provide:
 - @b3d::MeshCreateInformation::IndexType - Type of each index in the index buffer. They can be 32 or 16 bit, as specified by the @b3d::IndexType enum.
 - @b3d::MeshCreateInformation::SubMeshes - A mesh can have multiple sub-meshes. Each sub-mesh is described by an offset and a range of indices that belong to it. Sub-meshes can be used for rendering sections of a mesh, instead of all of it (for example if a single mesh uses different materials). By default all indices are considered to be part of a single mesh.
 - @b3d::MeshCreateInformation::Flags - Usage flag that specifies how the mesh is intended to be used, in a form of @b3d::MeshFlag enum.

Supported mesh usage flags are:
 - @b3d::MeshFlag::Static - Specify for normal meshes that are created once (or updated very rarely)
 - @b3d::MeshFlag::Dynamic - Specify for meshes that are updated often (e.g. every frame)
 - @b3d::MeshFlag::KeepCPUCopy - Specify that any data written to the mesh (from the CPU) will be cached internally, allowing it to be accessed through **Mesh::GetCachedData()**. Uses extra memory as data needs to be stored in both normal and GPU memory.
 - @b3d::MeshFlag::SupportsRayTracing - The mesh can be used as ray tracing geometry. Set by default, together with **Static**. It has no effect on **Dynamic** meshes, or on devices without ray tracing support. Setting the `gpu.RayTracing` config variable to false turns ray tracing off for every mesh, including meshes loaded with this flag. Ray tracing needs 32-bit indices and the vertex formats @b3d::RendererMeshData produces. A mesh in other formats can't be ray traced, and creating it with this flag logs a warning, so create such meshes without it. Leave it out for meshes that rays never hit, to save its small cost. See the [ray tracing](../../Developer_Manuals/Low_Level_rendering/rayTracing) manual.

~~~~~~~~~~~~~{.cpp}
// Creates an empty mesh with 36 indices and 8 vertices
MeshCreateInformation meshCreateInformation;
meshCreateInformation.VertexCount = 8;
meshCreateInformation.IndexCount = 36;

TShared<VertexDescription> vertexDescription = ...; // Vertex description creation is explained below
meshCreateInformation.VertexDescription = vertexDescription;

HMesh mesh = Mesh::Create(meshCreateInformation);
~~~~~~~~~~~~~

## Vertex description
To create a new vertex description object you call @b3d::VertexDescription constructor. You need to provide a list of vertex elements as an array. Each vertex element is identified by:
 - Type - Determines the size and format of that specific property (e.g. a 3D float for a position property). All supported types are provided in the @b3d::VertexElementType enum.
 - Semantic - Determines to which vertex GPU program input field will this property be mapped to. All supported semantic types are provided in the @b3d::VertexElementSemantic enum. Multiple types can be mapped to the same semantic by using the `semanticIdx` parameter.

~~~~~~~~~~~~~{.cpp}
// Create a vertex with a position, normal and UV coordinates
TInlineArray<VertexElement, 8> vertexElements;
vertexElements.Add(VertexElement(VET_FLOAT3, VES_POSITION));
vertexElements.Add(VertexElement(VET_FLOAT3, VES_NORMAL));
vertexElements.Add(VertexElement(VET_FLOAT2, VES_TEXCOORD));

TShared<VertexDescription> vertexDescription = B3DMakeShared<VertexDescription>(vertexElements);
~~~~~~~~~~~~~

You may also specify these optional properties, primarily useful for low-level rendering:
 - Stream index - Each vertex element can also be placed in a "stream". In the example above all the elements are in the 0th stream, but you can place different elements in different streams by providing a stream index. This can be useful if you are rendering the mesh with multiple GPU programs and not every GPU program requires all vertex elements, in which case you could only bind a subset of the vertex buffers and reduce the bandwidth costs by not sending the unnecessary data.

Meshes created from a @b3d::VertexLayout through @b3d::RendererMeshData (including imported meshes) split their attributes into up to three streams: positions in stream 0; normals, tangents, blend indices and blend weights in stream 1; texture coordinates and colors in the last stream. If there are no normals, tangents or bone weights, texture coordinates and colors move to stream 1. Keeping positions separate lets depth-only and shadow passes read only the positions, and lets the skin cache replace streams 0 and 1 with its own data. Use @b3d::VertexDescription::FindElement to find which stream an element is in.
 - Instance step rate - Values larger than 1 mean that data provided in the vertex buffer is not per vertex, but rather per instance. This is used for instanced rendering.

Once the **VertexDescription** structure has been filled, you can use it for initializing a **Mesh** as shown above.

# Writing mesh data
To fill an empty mesh or replace its geometry, pass a @b3d::MeshData object to @b3d::Mesh::WriteData.

~~~~~~~~~~~~~{.cpp}
TShared<MeshData> meshData = ...; // Explained below
// ... populate meshData

mesh->WriteData(meshData);
~~~~~~~~~~~~~

If the mesh has morph shapes, you can pass their vertex deltas as the second argument. Omit the deltas to keep the existing ones, or call **mesh->WriteData(nullptr, deltas)** to update only the deltas.

Use **MorphShapeDeltas::Create(vertexCount, shapeVertices)** to pack the vertices moved by each shape. To fill the packed data yourself, **MorphShapeDeltas::Create(vertexCount, deltaCount, shapeCount)** allocates zeroed vertex ranges and deltas. To supply both geometry and deltas at creation, set **MeshCreateInformation::MorphShapes** and call **Mesh::Create(meshCreateInformation, meshData, deltas)**.

Several uploads may read the same inputs at once. Wait for every write using an input before changing it. With **MeshFlag::KeepCPUCopy** the mesh takes shared ownership of the supplied objects. Treat them as read-only even after the upload finishes. If you need to keep editing the original geometry, allocate an independent buffer and copy the bytes before passing it to the mesh.

A geometry write normally recalculates the bounding box and sphere. Use **mesh->WriteData(meshData, nullptr, MeshBoundsMode::Preserve)** if the mesh already has the correct bounds. This avoids scanning all vertices when streaming geometry with known bounds.

## Creating mesh data
You can create @b3d::MeshData by calling @b3d::MeshData::Create(u32, u32, const TShared<VertexDescription>&, IndexType) and providing it with vertex description, index type and number of vertices and indices. You must ensure that the formats and sizes match the mesh this will be used on.

~~~~~~~~~~~~~{.cpp}
// Create mesh data able to contain 8 vertices of the format specified by vertexDescription, and 36 indices
TShared<MeshData> meshData = MeshData::Create(8, 36, vertexDescription);
~~~~~~~~~~~~~

You can also create **MeshData** using an existing mesh by calling @b3d::Mesh::AllocBuffer. This will create an object of adequate size and vertex description for use on that mesh.

~~~~~~~~~~~~~{.cpp}
TShared<MeshData> meshData = mesh->AllocBuffer();
~~~~~~~~~~~~~

## Populating mesh data
Once **MeshData** has been created you need to populate it with vertices and indices. This can be done in a few ways.

The most basic way is setting the data by using @b3d::MeshData::SetVertexData which set vertex data for a single vertex element all at once.

~~~~~~~~~~~~~{.cpp}
// Fill out the data for the 0th VES_POSITION element
Vector3 myVertexPositions[8];
for(u32 i = 0; i < 8; i++)
	myVertexPositions[i] = Vector3(i, i, 0); // Arbitrary

// Write the vertices
meshData->SetVertexData(VES_POSITION, (u8*)myVertexPositions, sizeof(myVertexPositions));
~~~~~~~~~~~~~

**SetVertexData**, **GetVertexData** and the methods below look an element up in stream 0, unless you provide another stream index.

You can also use @b3d::MeshData::GetElementData which will return a pointer to the starting point of the vertex data for a specific element. You can then iterate over the pointer to read/write values. Make sure to use @b3d::VertexDescription::GetVertexStride with the element's stream index to know how many bytes to advance between elements. This ensures you don't need to create an intermediate buffer like we did above.

~~~~~~~~~~~~~{.cpp}
// Fill out the data for the 0th VES_POSITION element, in whichever stream it is
const VertexDescription& vertexDescription = *meshData->GetVertexDescription();
u32 streamIndex = vertexDescription.FindElement(VES_POSITION)->GetStreamIndex();

u8* vertices = meshData->GetElementData(VES_POSITION, 0, streamIndex);
u32 stride = vertexDescription.GetVertexStride(streamIndex);

for(u32 i = 0; i < 8; i++)
{
	Vector3 myPosition(i, i, 0); // Arbitrary
	memcpy(vertices, &myPosition, sizeof(myPosition));

	vertices += stride;
}
~~~~~~~~~~~~~

And finally you can use iterators: @b3d::MeshData::GetVec2DataIter, @b3d::MeshData::GetVec3DataIter, @b3d::MeshData::GetVec4DataIter, @b3d::MeshData::GetDwordDataIter. They are similar to the previous example but you don't need to manually worry about the vertex stride, or going outside of valid bounds.

~~~~~~~~~~~~~{.cpp}
// Fill out the data for the VES_POSITION element
auto iterator = meshData->GetVec3DataIter(VES_POSITION);

Vector3 myPosition(0, 0, 0);
do {
	myPosition.x += 1.0f; // Arbitrary
	myPosition.y += 1.0f; // Arbitrary
} while(iterator.AddValue(myPosition)); // Automatically advances the iterator, and returns false when there's no more room
~~~~~~~~~~~~~

Writing indices is simpler and is done through @b3d::MeshData::GetIndices32 or @b3d::MeshData::GetIndices16 depending if the indices are 32 or 16 bit. The returned value is a pointer to the index buffer you can use to read/write the indices directly.

~~~~~~~~~~~~~{.cpp}
// Write 6 32-bit indices
u32* indices = meshData->GetIndices32();
indices[0] = 0;
indices[1] = 1;
indices[2] = 2;

indices[3] = 2;
indices[4] = 1;
indices[5] = 3;
~~~~~~~~~~~~~

## Discard on write
Writing to a dynamic mesh automatically discards its previous contents. This lets the GPU finish using the previous contents while the new data is written. **MeshFlag::UnorderedAccess** takes precedence over **Dynamic**.

# Reading cached CPU data
Create the mesh with **MeshFlag::KeepCPUCopy** to keep its geometry and morph shape deltas in system memory. @b3d::Mesh::GetCachedData and @b3d::Mesh::GetCachedMorphShapeDeltas reflect writes made through **Mesh::WriteData()**. Changes made directly on the render thread or GPU are only available through readback.

Treat both cached objects as read-only. Each accessor returns null until its data has been supplied. Writing only geometry or only deltas leaves the other cached object unchanged. After a write, call the accessors again to get the latest data.

~~~~~~~~~~~~~{.cpp}
TShared<const MeshData> meshData = mesh->GetCachedData();
if(!meshData)
	return;
~~~~~~~~~~~~~

After reading the data you can access it through @b3d::MeshData::GetVertexData, @b3d::MeshData::GetElementData or through iterators.

~~~~~~~~~~~~~{.cpp}
// Read the data for the VES_POSITION element, using iterators
u32 numberOfVertices = meshData->GetVertexCount();
u32 stride = meshData->GetVertexDescription()->GetVertexStride(0);
VertexElemIterator<const Vector3> iterator(meshData->GetElementData(VES_POSITION), stride, numberOfVertices);

Vector3* output = B3DNewMultiple<Vector3>(numberOfVertices);

for(u32 i = 0; i < numberOfVertices; i++)
{
	output[i] = iterator.GetValue(); // Returns current value
	iterator.MoveNext(); // Move to next vertex
}
~~~~~~~~~~~~~

You can also query various properties of the mesh and log them for debugging purposes.

~~~~~~~~~~~~~{.cpp}
u32 vertexCount = meshData->GetVertexCount();
u32 indexCount = meshData->GetIndexCount();
u32 indexElementSize = meshData->GetIndexElementSize();

B3D_LOG(Info, LogRenderer, "Mesh has {0} vertices and {1} indices", vertexCount, indexCount);
B3D_LOG(Info, LogRenderer, "Index element size: {0} bytes", indexElementSize);
~~~~~~~~~~~~~
