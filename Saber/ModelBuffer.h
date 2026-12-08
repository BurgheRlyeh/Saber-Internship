#ifndef MODEL_BUFFER_H
#define MODEL_BUFFER_H

#include "BoundingVolumes.h"

#include "HlslTypesDef.h"

struct ModelBuffer
{
    matrix modelMatrix;
    matrix normalMatrix;
    AABB aabb;
    BoundingSphere boundingSphere;
    uint4 materialId;

#ifdef __cplusplus
    ModelBuffer()
        : modelMatrix(DirectX::XMMatrixIdentity())
        , normalMatrix(DirectX::XMMatrixIdentity())
        , materialId{ 0, 0, 0, 0 }
    {}
    ModelBuffer(const DirectX::XMMATRIX& modelMatrix, size_t materialId = 0)
        : materialId{ 0, 0, 0, 0 }
    {
        UpdateMatrices(modelMatrix);
        SetMaterial(materialId);
    }

    void UpdateMatrices(const DirectX::XMMATRIX& newModelMatrix) {
        modelMatrix = newModelMatrix;
        normalMatrix = DirectX::XMMatrixTranspose(DirectX::XMMatrixInverse(nullptr, modelMatrix));
    }

    void SetMaterial(size_t newMaterialId) {
        materialId.x = newMaterialId;
    }
#endif
};

#include "HlslTypesUndef.h"

#endif  // MODEL_BUFFER_H
