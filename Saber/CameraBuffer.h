#ifndef CAMERA_BUFFER_H
#define CAMERA_BUFFER_H

#ifdef __cplusplus
#include "Camera.h"
#endif

#include "HlslTypesDef.h"

struct CameraBuffer {
    matrix viewProjMatrix;
    matrix invViewProjMatrix;
    matrix viewMatrix;
    matrix projMatrix;
    float4 cameraPosition;
    float4 nearFar; // x - near, y - far
    float4 viewFrustumPlanes[6];
    // To a multiple of 256: shadow views are bound as root CBVs one by one and read
    // by the lighting pass as a structured buffer of CameraBuffer, with the same stride
    float4 padding[8];

#ifdef __cplusplus
    void Update(const std::shared_ptr<Camera>& pCamera) {
        Update(*pCamera);
    }

    void Update(const Camera& camera) {
        viewMatrix = camera.GetViewMatrix();
        projMatrix = camera.GetProjectionMatrix();
        viewProjMatrix = DirectX::XMMatrixMultiply(viewMatrix, projMatrix);
        invViewProjMatrix = DirectX::XMMatrixInverse(nullptr, viewProjMatrix);

        DirectX::XMFLOAT3 pos{ camera.GetPosition() };
        cameraPosition = { pos.x, pos.y, pos.z, 0.f };

        const Camera::Settings& cameraSettings{ camera.GetSettings() };
        nearFar = { cameraSettings.nearPlane, cameraSettings.farPlane, 0.f, 0.f };

        camera.BuildViewFrustumPlanes(viewFrustumPlanes, &viewProjMatrix);
    }
#endif
};

#include "HlslTypesUndef.h"

#endif  // CAMERA_BUFFER_H
