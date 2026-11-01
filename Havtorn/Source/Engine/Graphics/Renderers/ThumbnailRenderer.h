// Copyright 2026 Team Havtorn. All Rights Reserved.

#pragma once

#include "SharedRendererData.h"
#include "GeometryRenderer.h"
#include "LightRenderer.h"

namespace Havtorn
{
	class CRHI;
	class CRenderManager;
	class CRenderStateManager;
	struct SRenderResource;

	struct SObjectBufferData
	{
		SMatrix ToWorld = SMatrix::Identity;
	};

	struct SStaticMeshThumbnailRenderData
	{
		SRenderResource* ObjectBuffer = nullptr;
		SRenderResource* ViewDataBuffer = nullptr;
		SRenderResource* VertexBuffer = nullptr;
		SRenderResource* IndexBuffer = nullptr;
		U32 IndexCount = 0;
	};

	struct SSkeletalMeshThumbnailRenderData
	{
		SRenderResource* ObjectBuffer = nullptr;
		SRenderResource* ViewDataBuffer = nullptr;
		SRenderResource* VertexBuffer = nullptr;
		SRenderResource* IndexBuffer = nullptr;
		SRenderResource* BoneBuffer = nullptr;
		SRenderResource* TransformBuffer = nullptr; // TODO.NW: This is not needed for thumbnail rendering. Would need a new input layout and vertex shader input to remove it
		U32 IndexCount = 0;
	};

	struct SMaterialThumbnailRenderData
	{
		SGeometryTargetRenderData GeometryTargetData;
		SGeometryConstantRenderData ViewData;
		SStaticMeshRenderData MeshData; 
		SLightConstantRenderData LightConstantData;
		SDirectionalLightRenderData LightData;
		SSkyboxRenderData SkyboxData;
		SMainTargetRenderData TargetData;
	};

	struct STextureThumbnailRenderData
	{
		SRenderResource* RenderTarget = nullptr;
		SRenderResource* TextureResource = nullptr;
	};

	struct SCubemapThumbnailRenderData
	{
		SRenderResource* TransformBuffer = nullptr;
		SRenderResource* UVRectBuffer = nullptr;
		SRenderResource* ColorBuffer = nullptr;
		SRenderResource* CubemapTexture = nullptr;
		U32 InstanceCount = 0;
	};

	class CThumbnailRenderer 
	{
	public:
		CThumbnailRenderer() = default;
		~CThumbnailRenderer() = default;
		bool Init(CRHI* rhi, CRenderManager* manager);

		ENGINE_API void SetupRender(const SMainTargetRenderData& targetData);
		ENGINE_API void RenderStaticMeshThumbnail(const SStaticMeshThumbnailRenderData& renderData);
		ENGINE_API void RenderSkeletalMeshThumbnail(const SSkeletalMeshThumbnailRenderData& renderData);
		ENGINE_API void RenderMaterialThumbnail(const SMaterialThumbnailRenderData& renderData);
		ENGINE_API void RenderTextureThumbnail(const STextureThumbnailRenderData& renderData);
		ENGINE_API void RenderCubemapTextureThumbnail(const SCubemapThumbnailRenderData& renderData);
	
	private:
		U16 StaticMeshThumbnailPSOIndex = 0;
		U16 SkeletalMeshThumbnailPSOIndex = 0;
		U16 CubemapTextureThumbnailPSOIndex = 0;

		CRenderManager* RenderManager = nullptr;
		CRenderStateManager* RenderStateManager = nullptr;
	};
}
