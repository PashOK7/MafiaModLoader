/* Internal engine binding for LS3D's indexed Direct3D 8 meshes. The engine
 * owns the layout and all resources. Mods only see MmlMeshPiece. A field
 * is a byte offset in its named object, never a pointer truncated to int. */
#ifndef MML_ENGINE_GEOMETRY_H
#define MML_ENGINE_GEOMETRY_H

typedef struct MmlEngineGeometry {
    unsigned size;
    unsigned visualType, visualMesh, boundCentre,
             boundRadius, objectFlags, meshLods,
             meshLod0, lodVerts, lodVb,
             lodFirstVert, lodGroups, lodFirstGroup,
             groupMat, groupFaces, groupNext,
             groupD3dIb, groupFirstIndex, materialFlags,
             vbFvf, vbStride, vbD3d;
} MmlEngineGeometry;

#endif
