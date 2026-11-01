// Copyright 2026 Team Havtorn. All Rights Reserved.

#include "hvpch.h"
#include "ThumbnailRenderer.h"

#include "Graphics/RenderManager.h"
#include "Graphics/RenderStateManager.h" 
#include "Graphics/RenderResourceRegistry.h"

namespace Havtorn
{
	bool CThumbnailRenderer::Init(CRHI* /*rhi*/, CRenderManager* manager)
	{
		RenderManager = manager;
		RenderStateManager = &RenderManager->GetRenderStateManager();

		const SPSODescription staticMeshThumbnail =
		{
			.VertexShader = RenderStateManager->VertexShaders[STATIC_U8(EVertexShaders::EditorPreviewStaticMesh)],
			.PixelShader = RenderStateManager->PixelShaders[STATIC_U8(EPixelShaders::EditorPreview)],
			.GeometryShader = nullptr,
			.ComputeShader = nullptr,
			.InputLayout = RenderStateManager->InputLayouts[STATIC_U8(EInputLayoutType::Pos3Nor3Tan3Bit3UV2)],
			.Topology = ETopologies::TriangleList,
			.BlendState = RenderStateManager->BlendStates[STATIC_U8(EBlendStates::Disable)],
			.RasterizerState = RenderStateManager->RasterizerStates[STATIC_U8(ERasterizerStates::BackfaceCulling)],
			.DepthStencilState = RenderStateManager->DepthStencilStates[STATIC_U8(EDepthStencilStates::Default)],
			.RootSignature = nullptr
		};
		StaticMeshThumbnailPSOIndex = RenderStateManager->AddPipelineStateObject(staticMeshThumbnail);

		const SPSODescription skeletalMeshThumbnail =
		{
			.VertexShader = RenderStateManager->VertexShaders[STATIC_U8(EVertexShaders::EditorPreviewSkeletalMesh)],
			.PixelShader = RenderStateManager->PixelShaders[STATIC_U8(EPixelShaders::EditorPreview)],
			.GeometryShader = nullptr,
			.ComputeShader = nullptr,
			.InputLayout = RenderStateManager->InputLayouts[STATIC_U8(EInputLayoutType::Pos3Nor3Tan3Bit3UV2BoneID4BoneWeight4Trans)],
			.Topology = ETopologies::TriangleList,
			.BlendState = RenderStateManager->BlendStates[STATIC_U8(EBlendStates::Disable)],
			.RasterizerState = RenderStateManager->RasterizerStates[STATIC_U8(ERasterizerStates::BackfaceCulling)],
			.DepthStencilState = RenderStateManager->DepthStencilStates[STATIC_U8(EDepthStencilStates::Default)],
			.RootSignature = nullptr
		};
		SkeletalMeshThumbnailPSOIndex = RenderStateManager->AddPipelineStateObject(skeletalMeshThumbnail);

		const SPSODescription textureCubeThumbnail =
		{
			.VertexShader = RenderStateManager->VertexShaders[STATIC_U8(EVertexShaders::Skybox)],
			.PixelShader = RenderStateManager->PixelShaders[STATIC_U8(EPixelShaders::Skybox)],
			.GeometryShader = nullptr,
			.ComputeShader = nullptr,
			.InputLayout = RenderStateManager->InputLayouts[STATIC_U8(EInputLayoutType::Position4)],
			.Topology = ETopologies::TriangleList,
			.BlendState = RenderStateManager->BlendStates[STATIC_U8(EBlendStates::Disable)],
			.RasterizerState = RenderStateManager->RasterizerStates[STATIC_U8(ERasterizerStates::FrontfaceCulling)],
			.DepthStencilState = RenderStateManager->DepthStencilStates[STATIC_U8(EDepthStencilStates::DepthFirst)],
			.RootSignature = nullptr
		};
		CubemapTextureThumbnailPSOIndex = RenderStateManager->AddPipelineStateObject(textureCubeThumbnail);

		return true;
	}

	void CThumbnailRenderer::SetupRender(const SMainTargetRenderData& targetData)
	{
		RenderStateManager->OMSetRenderTargets({ targetData.MainRenderTarget }, targetData.DepthTexture);
	}

	void CThumbnailRenderer::RenderStaticMeshThumbnail(const SStaticMeshThumbnailRenderData& renderData)
	{
		// TODO.NW: Figure out why the depth doesn't work
		
		// TODO.NW: Figure out if we need to set this
		//renderTarget.GetViewport().SetViewport();

		RenderStateManager->TrySetPipelineStateObject(StaticMeshThumbnailPSOIndex);

		RenderStateManager->IASetVertexBuffer(0, *renderData.VertexBuffer->DataBuffer);
		RenderStateManager->IASetIndexBuffer(*renderData.IndexBuffer->DataBuffer);

		RenderStateManager->VSSetConstantBuffer(0, *renderData.ViewDataBuffer->DataBuffer);
		RenderStateManager->VSSetConstantBuffer(1, *renderData.ObjectBuffer->DataBuffer);

		RenderStateManager->PSSetConstantBuffer(0, *renderData.ViewDataBuffer->DataBuffer);
	
		RenderStateManager->DrawIndexed(renderData.IndexCount, 0, 0);
		CRenderManager::NumberOfDrawCallsThisFrame++;
	}

	void CThumbnailRenderer::RenderSkeletalMeshThumbnail(const SSkeletalMeshThumbnailRenderData& renderData)
	{
		// TODO.NW: Figure out why the depth doesn't work

		// TODO.NW: Figure out if we need to set this
		//renderTarget.GetViewport().SetViewport();

		RenderStateManager->TrySetPipelineStateObject(SkeletalMeshThumbnailPSOIndex);

		RenderStateManager->IASetVertexBuffers(0, std::vector<SRenderResource*>{ renderData.VertexBuffer, renderData.TransformBuffer });
		RenderStateManager->IASetIndexBuffer(*renderData.IndexBuffer->DataBuffer);

		RenderStateManager->VSSetConstantBuffer(0, *renderData.ViewDataBuffer->DataBuffer);
		RenderStateManager->VSSetConstantBuffer(1, *renderData.ObjectBuffer->DataBuffer);
		RenderStateManager->VSSetConstantBuffer(2, *renderData.BoneBuffer->DataBuffer);

		RenderStateManager->PSSetConstantBuffer(0, *renderData.ViewDataBuffer->DataBuffer);

		RenderStateManager->DrawIndexed(renderData.IndexCount, 0, 0);
		CRenderManager::NumberOfDrawCallsThisFrame++;
	}

	void CThumbnailRenderer::RenderMaterialThumbnail(const SMaterialThumbnailRenderData& renderData)
	{
		RenderManager->GeometryRenderer.SetupRender(renderData.ViewData, renderData.GeometryTargetData);
		RenderManager->GeometryRenderer.RenderStaticMesh(renderData.MeshData);
		RenderManager->LightRenderer.SetupLightRender(renderData.ViewData, renderData.LightConstantData, renderData.TargetData);
		RenderManager->LightRenderer.RenderDirectionalLight(renderData.LightData);
		RenderManager->LightRenderer.RenderSkybox(renderData.SkyboxData);
	}

	void CThumbnailRenderer::RenderTextureThumbnail(const STextureThumbnailRenderData& renderData)
	{
		RenderManager->FullscreenRenderer.Render(
			SFullscreenRenderData{ 
				.PixelShader = EPixelShaders::FullscreenCopy, 
				.BlendState = EBlendStates::Disable,
				.RenderTarget = renderData.RenderTarget,
				.TextureResource1 = renderData.TextureResource
			});
	}

	void CThumbnailRenderer::RenderCubemapTextureThumbnail(const SCubemapThumbnailRenderData& renderData)
	{
		RenderStateManager->TrySetPipelineStateObject(CubemapTextureThumbnailPSOIndex);

		RenderStateManager->IASetVertexBuffer(0, RenderStateManager->VertexBuffers[STATIC_U8(EVertexBufferPrimitives::SkyboxCube)]);
		RenderStateManager->IASetIndexBuffer(RenderStateManager->IndexBuffers[STATIC_U8(EDefaultIndexBuffers::SkyboxCube)]);

		renderData.CubemapTexture->RenderTexture->SetAsPSResourceOnSlot(0);

		RenderStateManager->DrawIndexed(36, 0, 0);
		CRenderManager::NumberOfDrawCallsThisFrame++;
	}
}
