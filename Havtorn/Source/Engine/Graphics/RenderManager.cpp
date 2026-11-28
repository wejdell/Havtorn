// Copyright 2022 Team Havtorn. All Rights Reserved.

#include "hvpch.h"
#include "RenderManager.h"
#include "GraphicsUtilities.h"
#include <GeneralUtilities.h>
#include <MathTypes/MathUtilities.h>

#include "Engine.h"
#include "Input/InputMapper.h"
#include "Scene/World.h"
#include "Assets/AssetRegistry.h"

#include "Debug/DebugDrawUtility.h"

#include "ECS/ECSInclude.h"

#include "GraphicsStructs.h"
#include "GeometryPrimitives.h"
#include "DefaultRenderPassData.h"
#include "Assets/AssetFileHeader.h"

#include <algorithm>
#include <future>
#include <ranges>

#include <PlatformManager.h>
#include <RHI/RHI.h>

#include "Threading/ThreadManager.h"

#include <DirectXTex/DirectXTex.h>
#include <set>

namespace Havtorn
{
	U32 CRenderManager::NumberOfDrawCallsThisFrame = 0;

	CRenderManager::~CRenderManager()
	{
		Backbuffer.Release();
		RHI->GetSwapChain()->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0);

		GameThreadResourceRegistry->Deallocate(ERenderResourceDeallocationStrategy::ForceClear);
		RenderThreadResourceRegistry->Deallocate(ERenderResourceDeallocationStrategy::ForceClear);
	}

	bool CRenderManager::Init(CRHI* rhi, CPlatformManager* platformManager)
	{
		RHI = rhi;
		ResourceRegistryA.RenderManager = this;
		ResourceRegistryA.RHI = RHI;
		ResourceRegistryB.RenderManager = this;
		ResourceRegistryB.RHI = RHI;

		// Init renderer with texture factory, create noise texture as rendertexture
		ENGINE_ERROR_BOOL_MESSAGE(RenderTextureFactory.Init(rhi), "Failed to Init Fullscreen Texture Factory.");
		ENGINE_ERROR_BOOL_MESSAGE(RenderStateManager.Init(rhi), "Failed to Init Render State Manager.");
		ENGINE_ERROR_BOOL_MESSAGE(CustomRenderer.Init(rhi, this), "Failed to Init Custom Renderer.");
		ENGINE_ERROR_BOOL_MESSAGE(DebugRenderer.Init(rhi, this), "Failed to Init Debug Renderer.");
		ENGINE_ERROR_BOOL_MESSAGE(FullscreenRenderer.Init(rhi, this), "Failed to Init Fullscreen Renderer.");
		ENGINE_ERROR_BOOL_MESSAGE(GeometryRenderer.Init(rhi, this), "Failed to Init Geometry Renderer.");
		ENGINE_ERROR_BOOL_MESSAGE(LightRenderer.Init(rhi, this), "Failed to Init Light Renderer.");
		ENGINE_ERROR_BOOL_MESSAGE(SpriteRenderer.Init(rhi, this), "Failed to Init Sprite Renderer.");
		ENGINE_ERROR_BOOL_MESSAGE(ThumbnailRenderer.Init(rhi, this), "Failed to Init Thumbnail Renderer.");
		
		CurrentWindowResolution = platformManager->GetResolution();
		Backbuffer = RenderTextureFactory.CreateTexture("BackBuffer", rhi->GetBackbufferTexture());
		InitShadowmapAtlas(ShadowAtlasResolution);

		GEngine::GetInput()->GetActionDelegate(EInputActionEvent::CycleRenderViewModeForward).AddMember(this, &CRenderManager::CycleRenderViewMode);
		GEngine::GetInput()->GetActionDelegate(EInputActionEvent::CycleRenderViewModeBackward).AddMember(this, &CRenderManager::CycleRenderViewMode);
		GEngine::GetInput()->GetActionDelegate(EInputActionEvent::CycleRenderViewModeReset).AddMember(this, &CRenderManager::CycleRenderViewMode);
		// TODO.NW: Bind to on resolution changed?

		RenderStateManager.PSSetSampler(0, ESamplers::DefaultWrap);
		RenderStateManager.PSSetSampler(1, ESamplers::DefaultClamp);
		RenderStateManager.PSSetSampler(2, ESamplers::DefaultBorder);

		return true;
	}

	void CRenderManager::InitShadowmapAtlas(SVector2<F32> atlasResolution)
	{
		auto initShadowmapLOD = [this, atlasResolution](U16 mapsInLod, U16 startIndex, const SVector2<F32>& topLeftCoordinate)
			{
				const SVector2<F32> depth = { 0.0f, 1.0f };
				const SVector2<F32> widthAndHeight = atlasResolution * (1.0f / (mapsInLod / 2));
				InitShadowmapLOD(topLeftCoordinate, widthAndHeight, depth, atlasResolution, mapsInLod, startIndex);
			};

		initShadowmapLOD(8, 0, SVector2<F32>::Zero);
		initShadowmapLOD(16, 8, { 0.0f, atlasResolution.Y * 0.5f });
		initShadowmapLOD(32, 24, { 0.0f, atlasResolution.Y * 0.75f });
		initShadowmapLOD(128, 56, { 0.0f, atlasResolution.Y * 0.875f });
	}

	void CRenderManager::InitShadowmapLOD(SVector2<F32> topLeftCoordinate, const SVector2<F32>& widthAndHeight, const SVector2<F32>& depth, const SVector2<F32>& atlasResolution, U16 mapsInLod, U16 startIndex)
	{
		const float startingYCoordinate = topLeftCoordinate.Y;
		const U16 mapsPerRow = STATIC_U16(atlasResolution.X / widthAndHeight.X);
		for (U16 i = startIndex; i < startIndex + mapsInLod; i++)
		{
			const U16 relativeIndex = i - startIndex;
			topLeftCoordinate.X = STATIC_U16(relativeIndex % mapsPerRow) * widthAndHeight.X;
			topLeftCoordinate.Y = startingYCoordinate + STATIC_U16(relativeIndex / mapsPerRow) * widthAndHeight.Y;

			// TODO.NW: Add these to a specific "shadowmap viewports" collection to avoid confusion?
			RenderStateManager.AddViewport(topLeftCoordinate, widthAndHeight, depth);
		}
	}

	void CRenderManager::Render()
	{
		while (CThreadManager::RunRenderThread)
		{
			std::unique_lock<std::mutex> uniqueLock(CThreadManager::RenderMutex);
			CThreadManager::RenderCondition.wait(uniqueLock, []
				{ return CThreadManager::RenderThreadStatus == ERenderThreadStatus::ReadyToRender
				|| !CThreadManager::RunRenderThread; });

			GTime::BeginTracking(ETimerCategory::GPU);

			CRenderManager::NumberOfDrawCallsThisFrame = 0;
			RenderStateManager.ResetPSOHash();

			Backbuffer.ClearTexture();

			//if (RendererSkeletalAnimationBoneData != nullptr)
			//	SkeletalAnimationDataTextureCPU.WriteToCPUTexture(RendererSkeletalAnimationBoneData, SkeletalAnimationBoneDataSize);

			for (auto& [renderViewID, view] : (*RenderThreadRenderViews))
			{
				view.RenderResourceRegistry->ClearSharedResources();
				view.RenderTarget.ClearTexture();

				view.RenderGraph.Execute(this, view);

				if (WorldPlayState != EWorldPlayState::Playing)
					view.ExtractEditorData();
			}

			// RenderTarget should be complete as that is the texture we send to the viewport
			Backbuffer.SetAsActiveTarget();
			if (RenderThreadRenderViews->contains(WorldMainCameraEntity.GUID))
			{
				RenderThreadRenderViews->at(WorldMainCameraEntity.GUID).RenderTarget.SetAsPSResourceOnSlot(0);
				FullscreenRenderer.Render(EPixelShaders::FullscreenCopy, EBlendStates::Disable);
			}

			GTime::EndTracking(ETimerCategory::GPU);

			CThreadManager::RenderThreadStatus = ERenderThreadStatus::PostRender;
			uniqueLock.unlock();
			CThreadManager::RenderCondition.notify_one();
		}
	}

	void CRenderManager::UpdateResolution(SVector2<U16> newResolution)
	{
		CurrentWindowResolution = newResolution;

		RenderStateManager.ClearState();
		Backbuffer.Release();
		RHI->GetSwapChain()->ResizeBuffers(0, newResolution.X, newResolution.Y, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
		Backbuffer = RenderTextureFactory.CreateTexture("BackBuffer", RHI->GetBackbufferTexture());
		const std::string textureNameBase = std::string("_") + std::to_string(CurrentWindowResolution.X) + "x" + std::to_string(CurrentWindowResolution.Y);

		for (auto& [id, renderView] : (*GameThreadRenderViews))
		{
			renderView.ReleaseViewResources();
			renderView.ViewSize = CurrentWindowResolution;
			renderView.RenderGraph = CRenderGraph();
			renderView.RenderGraph.ResourceRegistry = GameThreadResourceRegistry;
			renderView.RenderTarget = RenderTextureFactory.CreateTexture(std::string(std::string("RT_") + std::string("MRT") + textureNameBase + std::string("_") + std::to_string(renderView.RenderViewID)).c_str(), renderView.ViewSize, DXGI_FORMAT_R16G16B16A16_FLOAT);
			renderView.EditorDataTexture = RenderTextureFactory.CreateTexture(std::string(std::string("RT_") + std::string("EditorData") + textureNameBase + std::string("_") + std::to_string(renderView.RenderViewID)).c_str(), renderView.ViewSize, DXGI_FORMAT_R32G32_UINT, true);
			renderView.WorldPositionTexture = RenderTextureFactory.CreateTexture(std::string(std::string("RT_") + std::string("WorldPosData") + textureNameBase + std::string("_") + std::to_string(renderView.RenderViewID)).c_str(), renderView.ViewSize, DXGI_FORMAT_R32G32B32A32_FLOAT, true);
		}

		for (auto& [id, renderView] : (*RenderThreadRenderViews))
		{
			renderView.ReleaseViewResources();
			renderView.ViewSize = CurrentWindowResolution;
			renderView.RenderGraph = CRenderGraph();
			renderView.RenderGraph.ResourceRegistry = RenderThreadResourceRegistry;
			renderView.RenderTarget = RenderTextureFactory.CreateTexture(std::string(std::string("RT_") + std::string("MRT") + textureNameBase + std::string("_") + std::to_string(renderView.RenderViewID)).c_str(), renderView.ViewSize, DXGI_FORMAT_R16G16B16A16_FLOAT);
			renderView.EditorDataTexture = RenderTextureFactory.CreateTexture(std::string(std::string("RT_") + std::string("EditorData") + textureNameBase + std::string("_") + std::to_string(renderView.RenderViewID)).c_str(), renderView.ViewSize, DXGI_FORMAT_R32G32_UINT, true);
			renderView.WorldPositionTexture = RenderTextureFactory.CreateTexture(std::string(std::string("RT_") + std::string("WorldPosData") + textureNameBase + std::string("_") + std::to_string(renderView.RenderViewID)).c_str(), renderView.ViewSize, DXGI_FORMAT_R32G32B32A32_FLOAT, true);
		}

		GameThreadResourceRegistry->Deallocate(ERenderResourceDeallocationStrategy::ForceClearTexturesOnly);
		RenderThreadResourceRegistry->Deallocate(ERenderResourceDeallocationStrategy::ForceClearTexturesOnly);
	}

	CRenderTexture CRenderManager::CreateRenderTextureFromData(const char* textureName, const SVector2<U16> size, const DXGI_FORMAT format, void* data, const U64 elementSize)
	{
		return std::move(RenderTextureFactory.CreateTextureFromData(textureName, size, format, data, elementSize));
	}

	U64 CRenderManager::GetEntityGUIDFromData(const U64 renderViewID, const U64 dataIndex) const
	{
		if (!GameThreadRenderViews->contains(renderViewID))
			return 0;
			
		const SRenderView& renderView = GameThreadRenderViews->at(renderViewID);

		if (dataIndex < renderView.EntityPerPixelDataSize)
		{
			U64* dataCopy = reinterpret_cast<U64*>(renderView.EntityPerPixelData);
			return dataCopy[dataIndex];
		}

		return 0;
	}

	SVector4 CRenderManager::GetWorldPositionFromData(const U64 renderViewID, const U64 dataIndex) const
	{
		if (!GameThreadRenderViews->contains(renderViewID))
			return SVector4::Zero;

		const SRenderView& renderView = GameThreadRenderViews->at(renderViewID);

		if (dataIndex < renderView.WorldPositionPerPixelDataSize)
		{
			SVector4* dataCopy = reinterpret_cast<SVector4*>(renderView.WorldPositionPerPixelData);
			return dataCopy[dataIndex];
		}

		return SVector4::Zero;
	}

	U32 CRenderManager::WriteToAnimationDataTexture(const std::string& /*animationName*/)
	{
		//if (!LoadedSkeletalAnims.contains(animationName))
		//	return 0;

		//SSkeletalAnimationAsset& asset = LoadedSkeletalAnims.at(animationName);
		//SystemSkeletalAnimationBoneData = asset.EncodedBoneAnimTransforms.data();
		//SkeletalAnimationBoneDataSize = sizeof(SBoneAnimDataTransform) * asset.EncodedBoneAnimTransforms.size();

		// TODO.NR: Return index of animation in texture
		return 0;
	}

	SRenderView* CRenderManager::GetRenderView(const U64 id)
	{
		if (GameThreadRenderViews->contains(id))
			return &GameThreadRenderViews->at(id);

		return nullptr;
	}

	bool CRenderManager::HasRenderView(const U64 id)
	{
		return GameThreadRenderViews->contains(id);
	}

	std::map<U64, SRenderView>* CRenderManager::GetRenderViews()
	{
		return GameThreadRenderViews;
	}

	void CRenderManager::AddDefaultPasses(SRenderView* renderView, const bool runEditorDataPasses)
	{
		renderView->RenderGraph.AddPass<SShadowmapPrePassData>("ShadowmapPrePass",
			[&](CRenderResourceRegistry& registry)
			{
				SShadowmapPrePassData passData;

				passData.TransformBufferHandle = passData.AddInput(registry.DeclareVertexBuffer<SMatrix>("Instanced Transform Buffer", renderView->RenderViewID, InstancedDrawInstanceLimit));
				passData.ViewDataBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SFrameBufferData>("Shadowmap Frame Buffer", renderView->RenderViewID));

				// TODO.NW: Figure out if it's reasonable to bind any other existing render target here, do they even need to be the same dimensions?
				passData.EmptyRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("Empty Render Target", ERenderResourceFormat::R8_UnsignedInt, SVector2<U16>(STATIC_U16(ShadowAtlasResolution.X), STATIC_U16(ShadowAtlasResolution.Y)), renderView->RenderViewID));
				passData.ShadowmapRenderTargetHandle = passData.AddOutput(registry.DeclareRenderDepth("Shadow Atlas Depth", ERenderResourceFormat::R32_Typeless, SVector2<U16>(STATIC_U16(ShadowAtlasResolution.X), STATIC_U16(ShadowAtlasResolution.Y)), renderView->RenderViewID));

				return passData;
			},
			[](const SShadowmapPrePassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& renderView)
			{
				SMainTargetRenderData targetData;
				targetData.MainRenderTarget = registry.GetResource(data.EmptyRenderTargetHandle);
				targetData.DepthTexture = registry.GetResource(data.ShadowmapRenderTargetHandle);
				renderManager->LightRenderer.SetupShadowPrepassRender(targetData);

				{
					SStaticMeshShadowRenderData rendererData;

					rendererData.TransformBuffer = registry.GetResource(data.TransformBufferHandle);
					rendererData.ViewDataBuffer = registry.GetResource(data.ViewDataBufferHandle);

					for (const SDirectionalLightDrawData& directionalLightData : renderView.DrawData.DirectionalLightDrawData)
					{
						rendererData.ShadowmapViewportIndex = directionalLightData.ShadowmapViewportIndex;
						const SShadowmapBufferData& bufferData = directionalLightData.ShadowmapBufferData;
						SFrameBufferData frameBufferData;
						frameBufferData.ToCameraFromWorld = bufferData.ToShadowmapView;
						frameBufferData.ToWorldFromCamera = bufferData.ToShadowmapView.FastInverse();
						frameBufferData.ToProjectionFromCamera = bufferData.ToShadowmapProjection;
						frameBufferData.ToCameraFromProjection = bufferData.ToShadowmapProjection.Inverse();
						frameBufferData.CameraPosition = bufferData.ShadowmapPosition;
						rendererData.ViewDataBuffer->DataBuffer->BindBuffer(frameBufferData);

						for (const auto& [drawID, shadowCasterData] : directionalLightData.ShadowCasterData)
						{
							rendererData.TransformBuffer->DataBuffer->BindBuffer(shadowCasterData.Transforms);
							rendererData.InstanceCount = STATIC_U32(shadowCasterData.Transforms.size());

							for (const SPrimitiveData& primitiveData : shadowCasterData.PrimitiveData)
							{
								rendererData.VertexBuffer = registry.GetResource(primitiveData.VertexBufferHandle);
								rendererData.IndexBuffer = registry.GetResource(primitiveData.IndexBufferHandle);
								rendererData.IndexCount = primitiveData.IndexCount;

								renderManager->LightRenderer.RenderStaticMeshDepthPrePass(rendererData);
							}
						}
					}

					for (const SPointLightDrawData& pointLightData : renderView.DrawData.PointLightDrawData)
					{
						rendererData.ShadowmapViewportIndex = pointLightData.ShadowmapViewportIndex;
						for (const SShadowmapBufferData& bufferData : pointLightData.ShadowmapBufferData)
						{
							SFrameBufferData frameBufferData;
							frameBufferData.ToCameraFromWorld = bufferData.ToShadowmapView;
							frameBufferData.ToWorldFromCamera = bufferData.ToShadowmapView.FastInverse();
							frameBufferData.ToProjectionFromCamera = bufferData.ToShadowmapProjection;
							frameBufferData.ToCameraFromProjection = bufferData.ToShadowmapProjection.Inverse();
							frameBufferData.CameraPosition = bufferData.ShadowmapPosition;
							rendererData.ViewDataBuffer->DataBuffer->BindBuffer(frameBufferData);

							for (const auto& [drawID, shadowCasterData] : pointLightData.ShadowCasterData)
							{
								rendererData.TransformBuffer->DataBuffer->BindBuffer(shadowCasterData.Transforms);
								rendererData.InstanceCount = STATIC_U32(shadowCasterData.Transforms.size());

								for (const SPrimitiveData& primitiveData : shadowCasterData.PrimitiveData)
								{
									rendererData.VertexBuffer = registry.GetResource(primitiveData.VertexBufferHandle);
									rendererData.IndexBuffer = registry.GetResource(primitiveData.IndexBufferHandle);
									rendererData.IndexCount = primitiveData.IndexCount;

									renderManager->LightRenderer.RenderStaticMeshDepthPrePass(rendererData);
								}
							}
						}
					}

					for (const SSpotlightDrawData& spotlightData : renderView.DrawData.SpotlightDrawData)
					{
						rendererData.ShadowmapViewportIndex = spotlightData.ShadowmapViewportIndex;
						const SShadowmapBufferData& bufferData = spotlightData.ShadowmapBufferData;
						SFrameBufferData frameBufferData;
						frameBufferData.ToCameraFromWorld = bufferData.ToShadowmapView;
						frameBufferData.ToWorldFromCamera = bufferData.ToShadowmapView.FastInverse();
						frameBufferData.ToProjectionFromCamera = bufferData.ToShadowmapProjection;
						frameBufferData.ToCameraFromProjection = bufferData.ToShadowmapProjection.Inverse();
						frameBufferData.CameraPosition = bufferData.ShadowmapPosition;
						rendererData.ViewDataBuffer->DataBuffer->BindBuffer(frameBufferData);

						for (const auto& [drawID, shadowCasterData] : spotlightData.ShadowCasterData)
						{
							rendererData.TransformBuffer->DataBuffer->BindBuffer(shadowCasterData.Transforms);
							rendererData.InstanceCount = STATIC_U32(shadowCasterData.Transforms.size());

							for (const SPrimitiveData& primitiveData : shadowCasterData.PrimitiveData)
							{
								rendererData.VertexBuffer = registry.GetResource(primitiveData.VertexBufferHandle);
								rendererData.IndexBuffer = registry.GetResource(primitiveData.IndexBufferHandle);
								rendererData.IndexCount = primitiveData.IndexCount;

								renderManager->LightRenderer.RenderStaticMeshDepthPrePass(rendererData);
							}
						}
					}
				}

				{
					// TODO.NW: Skeletal mesh shadows
				}
			}
		);

		renderView->RenderGraph.AddPass<SGBufferBasePassData>("GBufferBasePass",
			[&](CRenderResourceRegistry& registry)
			{
				SGBufferBasePassData passData;

				renderView->RenderGraph.AddDependency<SShadowmapPrePassData, SGBufferBasePassData>();

				passData.ViewDataBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SFrameBufferData>("View Data Buffer", renderView->RenderViewID));
				passData.TransformBufferHandle = passData.AddInput(registry.DeclareVertexBuffer<SMatrix>("Instanced Transform Buffer", renderView->RenderViewID, InstancedDrawInstanceLimit));
				passData.UVRectBufferHandle = passData.AddInput(registry.DeclareVertexBuffer<SVector4>("Instanced UV Rect Buffer", renderView->RenderViewID, InstancedDrawInstanceLimit));
				passData.ColorBufferHandle = passData.AddInput(registry.DeclareVertexBuffer<SVector4>("Instanced Color Buffer", renderView->RenderViewID, InstancedDrawInstanceLimit));
				passData.EntityBufferHandle = passData.AddInput(registry.DeclareVertexBuffer<SEntity>("Instanced Entity Buffer", renderView->RenderViewID, InstancedDrawInstanceLimit));
				passData.MaterialBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SMaterialBufferData>("Material Buffer", renderView->RenderViewID));
				passData.BoneBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SBoneBufferData>("Bone Buffer", renderView->RenderViewID));

				// NOTE.NW: It's interesting to note here that whenever we're rendering geometry, it's assumed we'd like to do it to a full resolution target. 
				// That may not be the case, and we might want to make use of the render view parameter in this case or have some option to decide for each pass 
				// how it should be handled.

				passData.GBufferAlbedoTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("GBuffer Albedo", ERenderResourceFormat::R8G8B8A8_UnsignedNormalizedInt, renderView));
				passData.GBufferWNormalTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("GBuffer World Normal", ERenderResourceFormat::R16G16B16A16_SignedNormalizedInt, renderView));
				passData.GBufferVNormalTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("GBuffer Vertex Normal", ERenderResourceFormat::R16G16B16A16_SignedNormalizedInt, renderView));
				passData.GBufferMaterialTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("GBuffer Material", ERenderResourceFormat::R8G8B8A8_UnsignedNormalizedInt, renderView));

				if (runEditorDataPasses)
				{
					passData.GBufferWorldPositionTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("GBuffer World Position", ERenderResourceFormat::R32G32B32A32_Float, renderView));
					passData.GBufferEditorDataTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("GBuffer Editor Data", ERenderResourceFormat::R32G32_UnsignedInt, renderView));
				}

				passData.IntermediateDepthTargetHandle = passData.AddOutput(registry.DeclareRenderDepth("Intermediate Depth", ERenderResourceFormat::R24G8_Typeless, renderView));

				return passData;
			},
			[=](const SGBufferBasePassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& renderView)
			{
				SFrameBufferData frameBufferData;
				frameBufferData.ToWorldFromCamera = renderView.ViewMatrix;
				frameBufferData.ToCameraFromWorld = renderView.ViewMatrix.FastInverse();
				frameBufferData.ToProjectionFromCamera = renderView.ProjectionMatrix;
				frameBufferData.ToCameraFromProjection = renderView.ProjectionMatrix.Inverse();
				frameBufferData.CameraPosition = renderView.ViewMatrix.GetTranslation4();
				SGeometryConstantRenderData constantRenderData;
				constantRenderData.ViewDataBuffer = registry.GetResource(data.ViewDataBufferHandle);
				constantRenderData.ViewDataBuffer->DataBuffer->BindBuffer(frameBufferData);

				SGeometryTargetRenderData targetRenderData;
				targetRenderData.AlbedoRenderTarget = registry.GetResource(data.GBufferAlbedoTargetHandle);
				targetRenderData.WorldNormalRenderTarget = registry.GetResource(data.GBufferWNormalTargetHandle);
				targetRenderData.VertexNormalRenderTarget = registry.GetResource(data.GBufferVNormalTargetHandle);
				targetRenderData.MaterialRenderTarget = registry.GetResource(data.GBufferMaterialTargetHandle);
				targetRenderData.DepthTexture = registry.GetResource(data.IntermediateDepthTargetHandle);

				SEditorRenderData editorData;
				if (runEditorDataPasses)
				{
					editorData.WorldPositionRenderTarget = registry.GetResource(data.GBufferWorldPositionTargetHandle);
					editorData.EditorDataRenderTarget = registry.GetResource(data.GBufferEditorDataTargetHandle);
					editorData.EntityBuffer = registry.GetResource(data.EntityBufferHandle);

					renderManager->GeometryRenderer.SetupRender(constantRenderData, targetRenderData, editorData);
				}
				else
				{
					renderManager->GeometryRenderer.SetupRender(constantRenderData, targetRenderData);
				}

				{
					SStaticMeshRenderData rendererData;
					rendererData.TransformBuffer = registry.GetResource(data.TransformBufferHandle);
					rendererData.MaterialBuffer = registry.GetResource(data.MaterialBufferHandle);

					for (auto& [drawID, meshData] : renderView.DrawData.StaticMeshDrawData) // Static Mesh Level
					{
						rendererData.TransformBuffer->DataBuffer->BindBuffer(meshData.Transforms);

						if (runEditorDataPasses)
							editorData.EntityBuffer->DataBuffer->BindBuffer(meshData.Entities);

						for (const SMeshDrawData& drawData : meshData.DrawData) // Sub Mesh Level
						{
							for (const SRenderResourceHandle& handle : drawData.MaterialTextureHandles) // Material Texture Level
								rendererData.MaterialTextures.emplace_back(registry.GetResource(handle));

							rendererData.MaterialBuffer->DataBuffer->BindBuffer(drawData.MaterialBufferData);

							rendererData.VertexBuffer = registry.GetResource(drawData.PrimitiveData.VertexBufferHandle);
							rendererData.IndexBuffer = registry.GetResource(drawData.PrimitiveData.IndexBufferHandle);

							rendererData.IndexCount = drawData.PrimitiveData.IndexCount;
							rendererData.InstanceCount = STATIC_U32(meshData.Transforms.size());

							// TODO.NW: Check this in full scene, do we need to make sure it ends up at the back of the list?
							// Do we need to rebind outputs (call SetupRender again)?
							if (runEditorDataPasses && drawID != CRenderManager::SkipEditorRenderDrawID)
								renderManager->GeometryRenderer.RenderStaticMesh(rendererData, editorData);
							else
								renderManager->GeometryRenderer.RenderStaticMesh(rendererData);
						}
					}
				}

				{
					SSkeletalMeshRenderData rendererData;
					rendererData.TransformBuffer = registry.GetResource(data.TransformBufferHandle);
					rendererData.MaterialBuffer = registry.GetResource(data.MaterialBufferHandle);
					rendererData.BoneBuffer = registry.GetResource(data.BoneBufferHandle);

					for (auto& [drawID, meshData] : renderView.DrawData.SkeletalMeshDrawData)
					{
						rendererData.TransformBuffer->DataBuffer->BindBuffer(meshData.Transforms);
						rendererData.BoneBuffer->DataBuffer->BindBuffer(meshData.Bones);

						if (runEditorDataPasses)
							editorData.EntityBuffer->DataBuffer->BindBuffer(meshData.Entities);

						for (const SMeshDrawData& drawData : meshData.DrawData)
						{
							for (const SRenderResourceHandle& handle : drawData.MaterialTextureHandles)
								rendererData.MaterialTextures.emplace_back(registry.GetResource(handle));

							rendererData.MaterialBuffer->DataBuffer->BindBuffer(drawData.MaterialBufferData);

							rendererData.VertexBuffer = registry.GetResource(drawData.PrimitiveData.VertexBufferHandle);
							rendererData.IndexBuffer = registry.GetResource(drawData.PrimitiveData.IndexBufferHandle);

							rendererData.IndexCount = drawData.PrimitiveData.IndexCount;
							rendererData.InstanceCount = STATIC_U32(meshData.Transforms.size());

							// TODO.NW: Check this in full scene, do we need to make sure it ends up at the back of the list?
							// Do we need to rebind outputs (call SetupRender again)?
							if (runEditorDataPasses && drawID != CRenderManager::SkipEditorRenderDrawID)
								renderManager->GeometryRenderer.RenderSkeletalMesh(rendererData, editorData);
							else
								renderManager->GeometryRenderer.RenderSkeletalMesh(rendererData);
						}
					}
				}

				{
					SSpriteRenderData rendererData;
					rendererData.TransformBuffer = registry.GetResource(data.TransformBufferHandle);
					rendererData.UVRectBuffer = registry.GetResource(data.UVRectBufferHandle);
					rendererData.ColorBuffer = registry.GetResource(data.ColorBufferHandle);

					for (auto& [spriteID, drawData] : renderView.DrawData.WorldSpaceSpriteDrawData)
					{
						rendererData.TransformBuffer->DataBuffer->BindBuffer(drawData.Transforms);
						rendererData.UVRectBuffer->DataBuffer->BindBuffer(drawData.UVRects);
						rendererData.ColorBuffer->DataBuffer->BindBuffer(drawData.Colors);

						if (runEditorDataPasses)
							editorData.EntityBuffer->DataBuffer->BindBuffer(drawData.Entities);

						rendererData.SpriteTexture = registry.GetResource(drawData.SpriteTextureHandle);
						rendererData.InstanceCount = STATIC_U32(drawData.Transforms.size());

						if (runEditorDataPasses)
							renderManager->SpriteRenderer.RenderEditorWorldSpaceSprite(rendererData, editorData);
						else
							renderManager->SpriteRenderer.RenderWorldSpaceSprite(rendererData);
					}
				}
			}
		);

		renderView->RenderGraph.AddPass<SGeometryDepthCopyPassData>("GeometryDepthCopy",
			[&](CRenderResourceRegistry& registry)
			{
				SGeometryDepthCopyPassData passData;

				renderView->RenderGraph.AddDependency<SGBufferBasePassData, SGeometryDepthCopyPassData>();

				passData.DepthTextureHandle = passData.AddInput(registry.DeclareRenderDepth("Intermediate Depth", ERenderResourceFormat::R24G8_Typeless, renderView));
				passData.DepthRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("Depth Copy", ERenderResourceFormat::R32_Float, renderView));

				return passData;
			},
			[](const SGeometryDepthCopyPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& /*renderView*/)
			{
				SFullscreenRenderData rendererData;
				rendererData.TextureResource1 = registry.GetResource(data.DepthTextureHandle);
				rendererData.RenderTarget = registry.GetResource(data.DepthRenderTargetHandle);
				rendererData.PixelShader = EPixelShaders::FullscreenCopyDepth;
				rendererData.BlendState = EBlendStates::Disable;
				renderManager->FullscreenRenderer.Render(rendererData);
			}
		);

		renderView->RenderGraph.AddPass<SGeometryDecalPassData>("GBufferDecalPass",
			[&](CRenderResourceRegistry& registry)
			{
				SGeometryDecalPassData passData;

				renderView->RenderGraph.AddDependency<SGBufferBasePassData, SGeometryDecalPassData>();
				renderView->RenderGraph.AddDependency<SGeometryDepthCopyPassData, SGeometryDecalPassData>();

				passData.ViewDataBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SFrameBufferData>("View Data Buffer", renderView->RenderViewID));
				passData.DepthCopyTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Depth Copy", ERenderResourceFormat::R32_Float, renderView));
				passData.TransformBufferHandle = passData.AddInput(registry.DeclareVertexBuffer<SMatrix>("Instanced Transform Buffer", renderView->RenderViewID, InstancedDrawInstanceLimit));
				passData.MaterialBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SMaterialBufferData>("Material Buffer", renderView->RenderViewID));

				passData.GBufferAlbedoTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("GBuffer Albedo", ERenderResourceFormat::R8G8B8A8_UnsignedNormalizedInt, renderView));
				passData.GBufferWNormalTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("GBuffer World Normal", ERenderResourceFormat::R16G16B16A16_SignedNormalizedInt, renderView));
				passData.GBufferVNormalTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("GBuffer Vertex Normal", ERenderResourceFormat::R16G16B16A16_SignedNormalizedInt, renderView));
				passData.GBufferMaterialTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("GBuffer Material", ERenderResourceFormat::R8G8B8A8_UnsignedNormalizedInt, renderView));
				passData.IntermediateDepthTargetHandle = passData.AddOutput(registry.DeclareRenderDepth("Intermediate Depth", ERenderResourceFormat::R24G8_Typeless, renderView));

				return passData;
			},
			[](const SGeometryDecalPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& renderView)
			{
				SFrameBufferData frameBufferData;
				frameBufferData.ToWorldFromCamera = renderView.ViewMatrix;
				frameBufferData.ToCameraFromWorld = renderView.ViewMatrix.FastInverse();
				frameBufferData.ToProjectionFromCamera = renderView.ProjectionMatrix;
				frameBufferData.ToCameraFromProjection = renderView.ProjectionMatrix.Inverse();
				frameBufferData.CameraPosition = renderView.ViewMatrix.GetTranslation4();
				SGeometryConstantRenderData constantRenderData;
				constantRenderData.ViewDataBuffer = registry.GetResource(data.ViewDataBufferHandle);
				constantRenderData.ViewDataBuffer->DataBuffer->BindBuffer(frameBufferData);

				SGeometryTargetRenderData targetRenderData;
				targetRenderData.AlbedoRenderTarget = registry.GetResource(data.GBufferAlbedoTargetHandle);
				targetRenderData.WorldNormalRenderTarget = registry.GetResource(data.GBufferWNormalTargetHandle);
				targetRenderData.VertexNormalRenderTarget = registry.GetResource(data.GBufferVNormalTargetHandle);
				targetRenderData.MaterialRenderTarget = registry.GetResource(data.GBufferMaterialTargetHandle);
				targetRenderData.DepthTexture = registry.GetResource(data.IntermediateDepthTargetHandle);

				renderManager->GeometryRenderer.SetupRender(constantRenderData, targetRenderData);

				SDecalRenderData rendererData;
				rendererData.TransformBuffer = registry.GetResource(data.TransformBufferHandle);
				rendererData.MaterialBuffer = registry.GetResource(data.MaterialBufferHandle);
				rendererData.DepthCopyTexture = registry.GetResource(data.DepthCopyTextureHandle);

				for (auto& [materialID, drawData] : renderView.DrawData.DecalDrawData)
				{
					rendererData.TransformBuffer->DataBuffer->BindBuffer(drawData.Transforms);
					rendererData.MaterialBuffer->DataBuffer->BindBuffer(drawData.MaterialBufferData);

					for (const SRenderResourceHandle& handle : drawData.MaterialTextureHandles)
						rendererData.MaterialTextures.emplace_back(registry.GetResource(handle));

					rendererData.InstanceCount = STATIC_U32(drawData.Transforms.size());

					renderManager->GeometryRenderer.RenderDecal(rendererData);
				}
			}
		);

		renderView->RenderGraph.AddPass<SSSAOPassData>("SSAO",
			[&](CRenderResourceRegistry& registry)
			{
				SSSAOPassData passData;

				renderView->RenderGraph.AddDependency<SGeometryDecalPassData, SSSAOPassData>();

				// TODO.NW: Figure out why we can't do a half resolution SSAO pass here, do we need to assign the viewports or something?
				// Also match it with the light pass below
				passData.SSAOBufferTextureHandle = passData.AddOutput(registry.DeclareRenderTexture("SSAO Blur Texture", ERenderResourceFormat::R16G16B16A16_Float, renderView));
				passData.DepthTextureHandle = passData.AddInput(registry.DeclareRenderDepth("Intermediate Depth", ERenderResourceFormat::R24G8_Typeless, renderView));
				passData.GBufferWNormalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("GBuffer World Normal", ERenderResourceFormat::R16G16B16A16_SignedNormalizedInt, renderView));
				passData.SSAOBlurTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("SSAO Blur Target", ERenderResourceFormat::R16G16B16A16_Float, renderView));

				return passData;
			},
			[](const SSSAOPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& /*renderView*/)
			{
				SFullscreenRenderData rendererData;
				rendererData.TextureResource1 = registry.GetResource(data.DepthTextureHandle);
				rendererData.TextureResource2 = registry.GetResource(data.GBufferWNormalTextureHandle);
				rendererData.RenderTarget = registry.GetResource(data.SSAOBufferTextureHandle);
				rendererData.PixelShader = EPixelShaders::FullscreenSSAO;
				rendererData.BlendState = EBlendStates::Disable;
				renderManager->FullscreenRenderer.Render(rendererData);

				rendererData.TextureResource1 = registry.GetResource(data.SSAOBufferTextureHandle);
				rendererData.RenderTarget = registry.GetResource(data.SSAOBlurTargetHandle);
				rendererData.PixelShader = EPixelShaders::FullscreenSSAOBlur;
				rendererData.BlendState = EBlendStates::Disable;
				renderManager->FullscreenRenderer.Render(rendererData);
			}
		);

		renderView->RenderGraph.AddPass<SLightPassData>("LightingPass",
			[&](CRenderResourceRegistry& registry)
			{
				SLightPassData passData;

				renderView->RenderGraph.AddDependency<SSSAOPassData, SLightPassData>();

				passData.ViewDataBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SFrameBufferData>("View Data Buffer", renderView->RenderViewID));
				passData.GBufferAlbedoTextureHandle = passData.AddInput(registry.DeclareRenderTexture("GBuffer Albedo", ERenderResourceFormat::R8G8B8A8_UnsignedNormalizedInt, renderView)); // slot 1
				passData.GBufferWNormalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("GBuffer World Normal", ERenderResourceFormat::R16G16B16A16_SignedNormalizedInt, renderView)); // slot 2
				passData.GBufferVNormalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("GBuffer Vertex Normal", ERenderResourceFormat::R16G16B16A16_SignedNormalizedInt, renderView)); // slot 3
				passData.GBufferMaterialTextureHandle = passData.AddInput(registry.DeclareRenderTexture("GBuffer Material", ERenderResourceFormat::R8G8B8A8_UnsignedNormalizedInt, renderView)); // slot 4
				passData.IntermediateDepthTextureHandle = passData.AddInput(registry.DeclareRenderDepth("Intermediate Depth", ERenderResourceFormat::R24G8_Typeless, renderView)); // slot 21
				passData.ShadowAtlasDepthTextureHandle = passData.AddInput(registry.DeclareRenderDepth("Shadow Atlas Depth", ERenderResourceFormat::R32_Typeless, SVector2<U16>(STATIC_U16(ShadowAtlasResolution.X), STATIC_U16(ShadowAtlasResolution.Y)), renderView->RenderViewID)); // slot 22
				passData.SSAOBlurTextureHandle = passData.AddInput(registry.DeclareRenderTexture("SSAO Blur Texture", ERenderResourceFormat::R16G16B16A16_Float, renderView)); // slot 23

				passData.DirectionalLightBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SDirectionalLightBufferData>("Directional Light Buffer", renderView->RenderViewID));
				passData.PointLightBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SDirectionalLightBufferData>("Point Light Buffer", renderView->RenderViewID));
				passData.SpotlightBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SDirectionalLightBufferData>("Spotlight Buffer", renderView->RenderViewID));
				passData.ShadowmapBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SShadowmapBufferData>("Shadowmap Buffer", renderView->RenderViewID, 6));
				passData.EmissiveBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SEmissiveBufferData>("Emissive Buffer", renderView->RenderViewID));

				//passData.MainRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("Main Render Target", &renderView->RenderTarget));
				passData.MainRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("Lit Scene", ERenderResourceFormat::R16G16B16A16_Float, renderView));

				return passData;
			},
			[](const SLightPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& renderView)
			{
				SFrameBufferData frameBufferData;
				frameBufferData.ToWorldFromCamera = renderView.ViewMatrix;
				frameBufferData.ToCameraFromWorld = renderView.ViewMatrix.FastInverse();
				frameBufferData.ToProjectionFromCamera = renderView.ProjectionMatrix;
				frameBufferData.ToCameraFromProjection = renderView.ProjectionMatrix.Inverse();
				frameBufferData.CameraPosition = renderView.ViewMatrix.GetTranslation4();
				SGeometryConstantRenderData viewData;
				viewData.ViewDataBuffer = registry.GetResource(data.ViewDataBufferHandle);
				viewData.ViewDataBuffer->DataBuffer->BindBuffer(frameBufferData);

				SLightConstantRenderData constantData;
				constantData.GBufferAlbedoTexture = registry.GetResource(data.GBufferAlbedoTextureHandle);
				constantData.GBufferWNormalTexture = registry.GetResource(data.GBufferWNormalTextureHandle);
				constantData.GBufferVNormalTexture = registry.GetResource(data.GBufferVNormalTextureHandle);
				constantData.GBufferMaterialTexture = registry.GetResource(data.GBufferMaterialTextureHandle);
				constantData.IntermediateDepthTexture = registry.GetResource(data.IntermediateDepthTextureHandle);
				constantData.ShadowAtlasDepthTexture = registry.GetResource(data.ShadowAtlasDepthTextureHandle);
				constantData.SSAOBlurTexture = registry.GetResource(data.SSAOBlurTextureHandle);

				SMainTargetRenderData targetData;
				targetData.MainRenderTarget = registry.GetResource(data.MainRenderTargetHandle);

				renderManager->LightRenderer.SetupLightRender(viewData, constantData, targetData);

				{
					SDirectionalLightRenderData rendererData;

					for (const SDirectionalLightDrawData& drawData : renderView.DrawData.DirectionalLightDrawData)
					{
						rendererData.LightBuffer = registry.GetResource(data.DirectionalLightBufferHandle);
						rendererData.LightBuffer->DataBuffer->BindBuffer(drawData.LightBufferData);

						rendererData.ShadowmapBuffer = registry.GetResource(data.ShadowmapBufferHandle);
						rendererData.ShadowmapBuffer->DataBuffer->BindBuffer(drawData.ShadowmapBufferData);

						rendererData.EmissiveBuffer = registry.GetResource(data.EmissiveBufferHandle);
						rendererData.EmissiveBuffer->DataBuffer->BindBuffer(SEmissiveBufferData{ .EmissiveStrength = 2.1f }); // TODO.NW: Extract this from fullscreenrenderer post processing buffer data

						rendererData.CubemapTexture = registry.GetResource(drawData.CubemapTextureHandle);

						renderManager->LightRenderer.RenderDirectionalLight(rendererData);
					}
				}

				{
					SPointLightRenderData rendererData;

					for (const SPointLightDrawData& drawData : renderView.DrawData.PointLightDrawData)
					{
						rendererData.LightBuffer = registry.GetResource(data.PointLightBufferHandle);
						rendererData.LightBuffer->DataBuffer->BindBuffer(drawData.LightBufferData);

						rendererData.ShadowmapBuffer = registry.GetResource(data.ShadowmapBufferHandle);
						rendererData.ShadowmapBuffer->DataBuffer->BindBuffer(drawData.ShadowmapBufferData.data());

						renderManager->LightRenderer.RenderPointLight(rendererData);
					}
				}

				{
					SSpotlightRenderData rendererData;

					for (const SSpotlightDrawData& drawData : renderView.DrawData.SpotlightDrawData)
					{
						rendererData.PointLightBuffer = registry.GetResource(data.PointLightBufferHandle);
						rendererData.PointLightBuffer->DataBuffer->BindBuffer(drawData.PointLightBufferData);

						rendererData.SpotlightBuffer = registry.GetResource(data.SpotlightBufferHandle);
						rendererData.SpotlightBuffer->DataBuffer->BindBuffer(drawData.SpotlightBufferData);

						rendererData.ShadowmapBuffer = registry.GetResource(data.ShadowmapBufferHandle);
						rendererData.ShadowmapBuffer->DataBuffer->BindBuffer(drawData.ShadowmapBufferData);

						renderManager->LightRenderer.RenderSpotlight(rendererData);
					}
				}

				if (renderView.SkyboxCubemapTextureHandle.IsValid())
				{
					targetData.DepthTexture = constantData.IntermediateDepthTexture;
					renderManager->LightRenderer.SetupSkyboxRender(viewData, targetData);

					SSkyboxRenderData rendererData;
					rendererData.CubemapTexture = registry.GetResource(renderView.SkyboxCubemapTextureHandle);
					renderManager->LightRenderer.RenderSkybox(rendererData);
				}
				// ändrat ssao till fullres, ändrade den här lit scene -> main render target från additiv blend till disable, 
				// renderade direkt till main render target innan. Behöver cleara alla texturerna vi använder innan vi använder dem nästa frame
				// (alltså resurser som fortfarande lever och inte plockats bort av resource registryn, men som fortfarande ägs av grafen)
				renderView.RenderTarget.SetAsActiveTarget();
				targetData.MainRenderTarget->RenderTexture->SetAsPSResourceOnSlot(0);
				renderManager->FullscreenRenderer.Render(EPixelShaders::FullscreenCopy, EBlendStates::Disable);

				// TODO.NW: See if there's any issue with binding depth for skybox and rendering to 
				// main target instead of keeping a LitScene copy
			}
		);

		renderView->RenderGraph.AddPass<SVolumetricLightPassData>("VolumetricAccumulationPass",
			[&](CRenderResourceRegistry& registry)
			{
				SVolumetricLightPassData passData;

				renderView->RenderGraph.AddDependency<SLightPassData, SVolumetricLightPassData>();
				renderView->RenderGraph.AddDependency<SShadowmapPrePassData, SVolumetricLightPassData>();

				passData.ViewDataBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SFrameBufferData>("View Data Buffer", renderView->RenderViewID));
				passData.IntermediateDepthTextureHandle = passData.AddInput(registry.DeclareRenderDepth("Intermediate Depth", ERenderResourceFormat::R24G8_Typeless, renderView)); // slot 21
				passData.ShadowAtlasDepthTextureHandle = passData.AddInput(registry.DeclareRenderDepth("Shadow Atlas Depth", ERenderResourceFormat::R32_Typeless, SVector2<U16>(STATIC_U16(ShadowAtlasResolution.X), STATIC_U16(ShadowAtlasResolution.Y)), renderView->RenderViewID)); // slot 22	
				passData.DirectionalLightBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SDirectionalLightBufferData>("Directional Light Buffer", renderView->RenderViewID));
				passData.PointLightBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SDirectionalLightBufferData>("Point Light Buffer", renderView->RenderViewID));
				passData.SpotlightBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SDirectionalLightBufferData>("Spotlight Buffer", renderView->RenderViewID));
				passData.VolumetricLightBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SVolumetricLightBufferData>("Volumetric Light Buffer", renderView->RenderViewID));
				passData.ShadowmapBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SShadowmapBufferData>("Shadowmap Buffer", renderView->RenderViewID, 6));

				passData.AccumulationRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("Volumetric Accumulation", ERenderResourceFormat::R16G16B16A16_Float, renderView, ERenderTextureSizeHint::HalfResolution));

				return passData;
			},
			[](const SVolumetricLightPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& renderView)
			{
				SFrameBufferData frameBufferData;
				frameBufferData.ToWorldFromCamera = renderView.ViewMatrix;
				frameBufferData.ToCameraFromWorld = renderView.ViewMatrix.FastInverse();
				frameBufferData.ToProjectionFromCamera = renderView.ProjectionMatrix;
				frameBufferData.ToCameraFromProjection = renderView.ProjectionMatrix.Inverse();
				frameBufferData.CameraPosition = renderView.ViewMatrix.GetTranslation4();
				SGeometryConstantRenderData viewData;
				viewData.ViewDataBuffer = registry.GetResource(data.ViewDataBufferHandle);
				viewData.ViewDataBuffer->DataBuffer->BindBuffer(frameBufferData);

				SVolumetricConstantRenderData constantData;
				constantData.IntermediateDepthTexture = registry.GetResource(data.IntermediateDepthTextureHandle);
				constantData.ShadowAtlasDepthTexture = registry.GetResource(data.ShadowAtlasDepthTextureHandle);

				SMainTargetRenderData targetData;
				targetData.MainRenderTarget = registry.GetResource(data.AccumulationRenderTargetHandle);

				renderManager->LightRenderer.SetupVolumetricRender(viewData, constantData, targetData);

				// TODO.NW: Find neat way of skipping these calls if the volumetrics aren't enabled
				{
					SVolumetricDirectionalLightRenderData rendererData;

					for (const SDirectionalLightDrawData& drawData : renderView.DrawData.DirectionalLightDrawData)
					{
						if (!drawData.RenderVolumetrics)
							continue;

						rendererData.LightBuffer = registry.GetResource(data.DirectionalLightBufferHandle);
						rendererData.LightBuffer->DataBuffer->BindBuffer(drawData.LightBufferData);

						rendererData.VolumetricLightBuffer = registry.GetResource(data.VolumetricLightBufferHandle);
						rendererData.VolumetricLightBuffer->DataBuffer->BindBuffer(drawData.VolumetricBufferData);

						rendererData.ShadowmapBuffer = registry.GetResource(data.ShadowmapBufferHandle);
						rendererData.ShadowmapBuffer->DataBuffer->BindBuffer(drawData.ShadowmapBufferData);

						renderManager->LightRenderer.RenderVolumetricDirectionalLight(rendererData);
					}
				}

				{
					SVolumetricPointLightRenderData rendererData;

					for (const SPointLightDrawData& drawData : renderView.DrawData.PointLightDrawData)
					{
						if (!drawData.RenderVolumetrics)
							continue;

						rendererData.LightBuffer = registry.GetResource(data.PointLightBufferHandle);
						rendererData.LightBuffer->DataBuffer->BindBuffer(drawData.LightBufferData);

						rendererData.VolumetricLightBuffer = registry.GetResource(data.VolumetricLightBufferHandle);
						rendererData.VolumetricLightBuffer->DataBuffer->BindBuffer(drawData.VolumetricBufferData);

						rendererData.ShadowmapBuffer = registry.GetResource(data.ShadowmapBufferHandle);
						rendererData.ShadowmapBuffer->DataBuffer->BindBuffer(drawData.ShadowmapBufferData);

						renderManager->LightRenderer.RenderVolumetricPointLight(rendererData);
					}
				}

				{
					SVolumetricSpotlightRenderData rendererData;

					for (const SSpotlightDrawData& drawData : renderView.DrawData.SpotlightDrawData)
					{
						if (!drawData.RenderVolumetrics)
							continue;

						rendererData.PointLightBuffer = registry.GetResource(data.PointLightBufferHandle);
						rendererData.PointLightBuffer->DataBuffer->BindBuffer(drawData.PointLightBufferData);

						rendererData.SpotlightBuffer = registry.GetResource(data.SpotlightBufferHandle);
						rendererData.SpotlightBuffer->DataBuffer->BindBuffer(drawData.SpotlightBufferData);

						rendererData.VolumetricLightBuffer = registry.GetResource(data.VolumetricLightBufferHandle);
						rendererData.VolumetricLightBuffer->DataBuffer->BindBuffer(drawData.VolumetricBufferData);

						rendererData.ShadowmapBuffer = registry.GetResource(data.ShadowmapBufferHandle);
						rendererData.ShadowmapBuffer->DataBuffer->BindBuffer(drawData.ShadowmapBufferData);

						renderManager->LightRenderer.RenderVolumetricSpotlight(rendererData);
					}
				}
			}
		);

		renderView->RenderGraph.AddPass<SVolumetricBlurPassData>("VolumetricBlurPass",
			[&](CRenderResourceRegistry& registry)
			{
				SVolumetricBlurPassData passData;

				renderView->RenderGraph.AddDependency<SVolumetricLightPassData, SVolumetricBlurPassData>();
				renderView->RenderGraph.AddDependency<SVolumetricBlurPassData, SBloomPassData>();

				passData.DepthTextureHandle = passData.AddInput(registry.DeclareRenderDepth("Intermediate Depth", ERenderResourceFormat::R24G8_Typeless, renderView));
				passData.DownsamplingDepthTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Downsampling Depth", ERenderResourceFormat::R32_Float, renderView, ERenderTextureSizeHint::HalfResolution));
				passData.PrimaryBlurTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Volumetric Accumulation", ERenderResourceFormat::R16G16B16A16_Float, renderView, ERenderTextureSizeHint::HalfResolution));
				passData.SecondaryBlurTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Volumetric Blur", ERenderResourceFormat::R16G16B16A16_Float, renderView, ERenderTextureSizeHint::HalfResolution));

				passData.RenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture(&renderView->RenderTarget, renderView->RenderViewID));

				return passData;
			},
			[](const SVolumetricBlurPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& /*renderView*/)
			{
				SBilateralBlurRenderData rendererData;
				rendererData.RenderTarget = registry.GetResource(data.RenderTargetHandle);
				rendererData.DepthTexture = registry.GetResource(data.DepthTextureHandle);
				rendererData.DownsamplingDepthTexture = registry.GetResource(data.DownsamplingDepthTextureHandle);
				rendererData.PrimaryBlurTexture = registry.GetResource(data.PrimaryBlurTextureHandle);
				rendererData.SecondaryBlurTexture = registry.GetResource(data.SecondaryBlurTextureHandle);
				renderManager->FullscreenRenderer.RenderBilateralBlur(rendererData);
			}
		);

		renderView->RenderGraph.AddPass<SUIPassData>("UIPass",
			[&](CRenderResourceRegistry& registry)
			{
				SUIPassData passData;

				renderView->RenderGraph.AddDependency<STonemappingPassData, SUIPassData>();
				renderView->RenderGraph.AddDependency<SUIPassData, SAntialiasingPassData>();

				passData.TransformBufferHandle = passData.AddInput(registry.DeclareVertexBuffer<SMatrix>("Instanced Transform Buffer", renderView->RenderViewID, InstancedDrawInstanceLimit));
				passData.UVRectBufferHandle = passData.AddInput(registry.DeclareVertexBuffer<SVector4>("Instanced UV Rect Buffer", renderView->RenderViewID, InstancedDrawInstanceLimit));
				passData.ColorBufferHandle = passData.AddInput(registry.DeclareVertexBuffer<SVector4>("Instanced Color Buffer", renderView->RenderViewID, InstancedDrawInstanceLimit));

				passData.MainRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("Tonemapped Texture", ERenderResourceFormat::R16G16B16A16_Float, renderView));

				// NW: Should this pass have depth?
				passData.DepthTargetHandle = passData.AddOutput(registry.DeclareRenderDepth("Intermediate Depth", ERenderResourceFormat::R24G8_Typeless, renderView));

				return passData;
			},
			[](const SUIPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& renderView)
			{
				SMainTargetRenderData targetData;
				targetData.MainRenderTarget = registry.GetResource(data.MainRenderTargetHandle);
				targetData.DepthTexture = registry.GetResource(data.DepthTargetHandle);
				renderManager->SpriteRenderer.SetupScreenSpaceRender(targetData);

				{
					SSpriteRenderData rendererData;
					rendererData.TransformBuffer = registry.GetResource(data.TransformBufferHandle);
					rendererData.UVRectBuffer = registry.GetResource(data.UVRectBufferHandle);
					rendererData.ColorBuffer = registry.GetResource(data.ColorBufferHandle);

					for (auto& [spriteID, drawData] : renderView.DrawData.UISpriteDrawData)
					{
						rendererData.TransformBuffer->DataBuffer->BindBuffer(drawData.Transforms);
						rendererData.UVRectBuffer->DataBuffer->BindBuffer(drawData.UVRects);
						rendererData.ColorBuffer->DataBuffer->BindBuffer(drawData.Colors);

						rendererData.SpriteTexture = registry.GetResource(drawData.SpriteTextureHandle);

						rendererData.InstanceCount = STATIC_U32(drawData.Transforms.size());

						renderManager->SpriteRenderer.RenderScreenSpaceSprite(rendererData);
					}
				}
			}
		);

		renderView->RenderGraph.AddPass<SDebugDrawPassData>("DebugLines",
			[&](CRenderResourceRegistry& registry)
			{
				SDebugDrawPassData passData;

				renderView->RenderGraph.AddDependency<STonemappingPassData, SDebugDrawPassData>();
				renderView->RenderGraph.AddDependency<SDebugDrawPassData, SAntialiasingPassData>();

				passData.ViewDataBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SFrameBufferData>("View Data Buffer", renderView->RenderViewID));
				passData.DebugObjectBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SDebugShapeObjectBufferData>("Debug Shape Buffer", renderView->RenderViewID));

				passData.MainRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("Tonemapped Texture", ERenderResourceFormat::R16G16B16A16_Float, renderView));
				passData.DepthTargetHandle = passData.AddOutput(registry.DeclareRenderDepth("Intermediate Depth", ERenderResourceFormat::R24G8_Typeless, renderView));

				return passData;
			},
			[](const SDebugDrawPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& renderView)
			{
				if (renderManager->WorldPlayState == EWorldPlayState::Playing || renderManager->CurrentRenderViewMode == ERenderViewMode::Game)
					return;

				SDebugRenderData rendererData;
				rendererData.ObjectBuffer = registry.GetResource(data.DebugObjectBufferHandle);
				SDebugShapeObjectBufferData bufferData;

				SFrameBufferData frameBufferData;
				frameBufferData.ToWorldFromCamera = renderView.ViewMatrix;
				frameBufferData.ToCameraFromWorld = renderView.ViewMatrix.FastInverse();
				frameBufferData.ToProjectionFromCamera = renderView.ProjectionMatrix;
				frameBufferData.ToCameraFromProjection = renderView.ProjectionMatrix.Inverse();
				frameBufferData.CameraPosition = renderView.ViewMatrix.GetTranslation4();
				SGeometryConstantRenderData viewData;
				viewData.ViewDataBuffer = registry.GetResource(data.ViewDataBufferHandle);
				viewData.ViewDataBuffer->DataBuffer->BindBuffer(frameBufferData);

				SMainTargetRenderData targetData;
				targetData.MainRenderTarget = registry.GetResource(data.MainRenderTargetHandle);
				targetData.DepthTexture = registry.GetResource(data.DepthTargetHandle);

				auto fillRendererData = [&](const SDebugObjectDrawData& drawData)
					{
						bufferData.ToWorldFromObject = drawData.ToWorldFromObject;
						bufferData.Color = drawData.Color;
						bufferData.HalfThickness = drawData.HalfThickness;

						rendererData.ObjectBuffer->DataBuffer->BindBuffer(bufferData);
						rendererData.VertexBuffer = registry.GetResource(drawData.PrimitiveData.VertexBufferHandle);
						rendererData.IndexBuffer = registry.GetResource(drawData.PrimitiveData.IndexBufferHandle);
						rendererData.IndexCount = drawData.PrimitiveData.IndexCount;

						return rendererData;
					};

				renderManager->DebugRenderer.SetupDepthRender(viewData, targetData);
				{
					for (const SDebugObjectDrawData& drawData : renderView.DrawData.DebugObjectsDepth3D)
						renderManager->DebugRenderer.RenderDebugShape3D(fillRendererData(drawData));

					for (const SDebugObjectDrawData& drawData : renderView.DrawData.DebugObjectsDepth2D)
						renderManager->DebugRenderer.RenderDebugShape2D(fillRendererData(drawData));
				}

				renderManager->DebugRenderer.SetupNoDepthRender(viewData, targetData);
				{
					for (const SDebugObjectDrawData& drawData : renderView.DrawData.DebugObjectsNoDepth3D)
						renderManager->DebugRenderer.RenderDebugShape3D(fillRendererData(drawData));

					for (const SDebugObjectDrawData& drawData : renderView.DrawData.DebugObjectsNoDepth2D)
						renderManager->DebugRenderer.RenderDebugShape2D(fillRendererData(drawData));
				}
			}
		);

		AddPostProcessingPasses(renderView);
	}

	void CRenderManager::AddPostProcessingPasses(SRenderView* renderView)
	{
		renderView->RenderGraph.AddPass<SBloomPassData>("Bloom",
			[&](CRenderResourceRegistry& registry)
			{
				SBloomPassData passData;

				renderView->RenderGraph.AddDependency<SLightPassData, SBloomPassData>();
				renderView->RenderGraph.AddDependency<SBloomPassData, STonemappingPassData>();

				passData.BloomBufferTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Bloom Buffer", ERenderResourceFormat::R16G16B16A16_Float, renderView));
				passData.TargetCopyTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Render Target Copy", ERenderResourceFormat::R16G16B16A16_Float, renderView));
				passData.HalfResolutionTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Half Resolution Target", ERenderResourceFormat::R16G16B16A16_Float, renderView, ERenderTextureSizeHint::HalfResolution));
				passData.PrimaryBlurTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Primary Blur Texture", ERenderResourceFormat::R16G16B16A16_Float, renderView, ERenderTextureSizeHint::QuarterResolution));
				passData.SecondaryBlurTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Secondary Blur Texture", ERenderResourceFormat::R16G16B16A16_Float, renderView, ERenderTextureSizeHint::QuarterResolution));

				passData.MainRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture(&renderView->RenderTarget, renderView->RenderViewID));

				return passData;
			},
			[](const SBloomPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& /*renderView*/)
			{
				SFullscreenRenderData fullscreenRenderData;
				fullscreenRenderData.PixelShader = EPixelShaders::FullscreenCopy;
				fullscreenRenderData.BlendState = EBlendStates::Disable;
				fullscreenRenderData.RenderTarget = registry.GetResource(data.TargetCopyTextureHandle);
				fullscreenRenderData.TextureResource1 = registry.GetResource(data.MainRenderTargetHandle);
				renderManager->FullscreenRenderer.Render(fullscreenRenderData);

				SGaussianBlurRenderData blurRenderData;
				blurRenderData.RenderTarget = registry.GetResource(data.BloomBufferTextureHandle);
				blurRenderData.HalfResolutionTexture = registry.GetResource(data.HalfResolutionTextureHandle);
				blurRenderData.PrimaryBlurTexture = registry.GetResource(data.PrimaryBlurTextureHandle);
				blurRenderData.SecondaryBlurTexture = registry.GetResource(data.SecondaryBlurTextureHandle);
				renderManager->FullscreenRenderer.RenderGaussianBlur(blurRenderData);

				// TODO.NW: Could potentially be a thing to additively blend on the bloom buffer directly 
				// to the render target, using only one resource (and additive blend state)
				// Alternatively, use a UAV?
				fullscreenRenderData.PixelShader = EPixelShaders::FullscreenBloom;
				fullscreenRenderData.BlendState = EBlendStates::Disable;
				fullscreenRenderData.RenderTarget = registry.GetResource(data.MainRenderTargetHandle);
				fullscreenRenderData.TextureResource1 = registry.GetResource(data.TargetCopyTextureHandle);
				fullscreenRenderData.TextureResource2 = registry.GetResource(data.BloomBufferTextureHandle);
				renderManager->FullscreenRenderer.Render(fullscreenRenderData);
			}
		);

		renderView->RenderGraph.AddPass<STonemappingPassData>("Tonemapping",
			[&](CRenderResourceRegistry& registry)
			{
				STonemappingPassData passData;

				passData.RenderTargetTextureHandle = passData.AddInput(registry.DeclareRenderTexture(&renderView->RenderTarget, renderView->RenderViewID));
				passData.TonemappingTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("Tonemapped Texture", ERenderResourceFormat::R16G16B16A16_Float, renderView));

				return passData;
			},
			[](const STonemappingPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& /*renderView*/)
			{
				SFullscreenRenderData rendererData;
				rendererData.TextureResource1 = registry.GetResource(data.RenderTargetTextureHandle);
				rendererData.RenderTarget = registry.GetResource(data.TonemappingTargetHandle);
				rendererData.PixelShader = EPixelShaders::FullscreenTonemap;
				rendererData.BlendState = EBlendStates::Disable;
				renderManager->FullscreenRenderer.Render(rendererData);
			}
		);

		renderView->RenderGraph.AddPass<SAntialiasingPassData>("Antialiasing",
			[&](CRenderResourceRegistry& registry)
			{
				SAntialiasingPassData passData;

				renderView->RenderGraph.AddDependency<STonemappingPassData, SAntialiasingPassData>();

				passData.TonemappedTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Tonemapped Texture", ERenderResourceFormat::R16G16B16A16_Float, renderView));
				passData.AntialiasingTargetHandle = passData.AddOutput(registry.DeclareRenderTexture("Antialiased Target", ERenderResourceFormat::R16G16B16A16_Float, renderView));

				return passData;
			},
			[](const SAntialiasingPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& /*renderView*/)
			{
				SFullscreenRenderData rendererData;
				rendererData.TextureResource1 = registry.GetResource(data.TonemappedTextureHandle);
				rendererData.RenderTarget = registry.GetResource(data.AntialiasingTargetHandle);
				rendererData.PixelShader = EPixelShaders::FullscreenFXAA;
				rendererData.BlendState = EBlendStates::Disable;
				renderManager->FullscreenRenderer.Render(rendererData);
			}
		);

		renderView->RenderGraph.AddPass<SGammaCorrectionPassData>("GammaCorrection",
			[&](CRenderResourceRegistry& registry)
			{
				SGammaCorrectionPassData passData;

				renderView->RenderGraph.AddDependency<SAntialiasingPassData, SGammaCorrectionPassData>();

				passData.AntialiasedTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Antialiased Target", ERenderResourceFormat::R16G16B16A16_Float, renderView));
				passData.MainRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture(&renderView->RenderTarget, renderView->RenderViewID));

				return passData;
			},
			[](const SGammaCorrectionPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& /*renderView*/)
			{
				SFullscreenRenderData rendererData;
				rendererData.TextureResource1 = registry.GetResource(data.AntialiasedTextureHandle);
				rendererData.RenderTarget = registry.GetResource(data.MainRenderTargetHandle);
				rendererData.PixelShader = EPixelShaders::FullscreenGammaCorrection;
				rendererData.BlendState = EBlendStates::Disable;
				renderManager->FullscreenRenderer.Render(rendererData);
			}
		);

		const bool runDebugPass = WorldPlayState != EWorldPlayState::Playing && CurrentRenderViewMode != ERenderViewMode::All && CurrentRenderViewMode != ERenderViewMode::Game;

		renderView->RenderGraph.AddPass<SFinalizePassData>("Finalize",
			[&](CRenderResourceRegistry& registry)
			{
				SFinalizePassData passData;
				passData.SetIsRootPass();

				//// TODO.NW: Figure out how to do this, potentially in the Finalize pass
				//CRenderViewport viewport = CRenderViewport(RHI, 0.0f, 0.0f, 256.0f, 256.0f, 0.0f, 1.0f);
				//viewport.SetViewport();
				//ShadowAtlasDepth.SetAsPSResourceOnSlot(0);
				////RenderFullscreenPass(EPixelShaders::FullscreenCopyDepth, EBlendStates::Disable);

				// TODO.NW: Figure out what we can do debug wise. What can we do to override
				// Rasterizer states globally (for geometry) for wireframe debugging?
				// if (!RenderManager->ParseDebugBuffer)
				
				if (runDebugPass)
				{
					registry.RenderManager->SetRenderDebugParams(renderView, registry, passData);
				}
				else
				{
					renderView->RenderGraph.AddDependency<SGammaCorrectionPassData, SFinalizePassData>();
				}

				return passData;
			},
			[](const SFinalizePassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& /*renderView*/)
			{
				if (renderManager->WorldPlayState != EWorldPlayState::Playing && renderManager->CurrentRenderViewMode != ERenderViewMode::All && renderManager->CurrentRenderViewMode != ERenderViewMode::Game)
				{
					renderManager->RunRenderDebug(registry, data);
				}
			}
		);
	}

	SPostProcessingBufferData CRenderManager::GetPostProcessingBufferData() const
	{
		return FullscreenRenderer.GetPostProcessBuffer();
	}

	void CRenderManager::SetPostProcessingBufferData(const SPostProcessingBufferData& data)
	{
		FullscreenRenderer.SetPostProcessBuffer(data);
	}

	void CRenderManager::SyncCrossThreadResources(const CWorld* world, const SVector2<U16>& windowResizeTarget)
	{
		SwapRenderViews(windowResizeTarget);
		std::swap(SystemSkeletalAnimationBoneData, RendererSkeletalAnimationBoneData);
		SetWorldMainCameraEntity(world->GetMainCamera());
		SetWorldEditorRenderExemptEntity(world->GetEditorRenderExemptEntity());
		SetWorldPlayState(world->GetWorldPlayState());
		RenderStateManager.FlushShaderChanges();
	}

	void CRenderManager::SetWorldMainCameraEntity(const SEntity& entity)
	{
		WorldMainCameraEntity = entity;
	}

	void CRenderManager::SetWorldEditorRenderExemptEntity(const SEntity& entity)
	{
		WorldEditorRenderExemptEntity = entity;
	}

	void CRenderManager::SetWorldPlayState(EWorldPlayState playState)
	{
		WorldPlayState = playState;
	}

	CRenderTexture* CRenderManager::GetRenderTargetTexture(const U64 renderViewID) const
	{
		if (GameThreadRenderViews->contains(renderViewID))
			return &GameThreadRenderViews->at(renderViewID).RenderTarget;

		return nullptr;
	}

	CRenderResourceRegistry& CRenderManager::GetRenderResourceRegistry()
	{
		return *GameThreadResourceRegistry;
	}

	CRenderTextureFactory& CRenderManager::GetRenderTextureFactory()
	{
		return RenderTextureFactory;
	}

	CRenderStateManager& CRenderManager::GetRenderStateManager()
	{
		return RenderStateManager;
	}

	void CRenderManager::SwapRenderViews(const SVector2<U16>& windowResizeTarget)
	{
		std::vector<U64> idsToErase = {};
		for (auto& [id, view] : *RenderThreadRenderViews)
		{
			if (RenderViewCallbacks.contains(id))
			{
				RenderViewCallbacks.at(id)(view.RenderTarget);
				// TODO.NW: Resources are released by the view on destruction. 
				// We might want to keep shared ptrs to all render assets to manage this in a better way?
				// Where ownership makes sense that is.
				view.RenderTarget = CRenderTexture();
				RenderViewCallbacks.erase(id);
				idsToErase.push_back(id);
			}
		}

		if (windowResizeTarget.LengthSquared() > 0)
			UpdateResolution(windowResizeTarget);
		
		RenderThreadResourceRegistry->Deallocate(ERenderResourceDeallocationStrategy::CheckLifetime);

		std::swap(GameThreadRenderViews, RenderThreadRenderViews);
		std::swap(GameThreadResourceRegistry, RenderThreadResourceRegistry);
		for (const U64& id : idsToErase)
		{
			UnrequestRenderView(id);
			UnrequestRenderView(id, RenderThreadRenderViews, RenderThreadResourceRegistry);
		}

		for (auto& [id, view] : *RenderThreadRenderViews)
		{
			view.RenderResourceRegistry = RenderThreadResourceRegistry;
			view.RenderGraph.ResourceRegistry = RenderThreadResourceRegistry;
			RequestRenderView(id);
		}

		idsToErase = {};
		for (auto& [id, view] : *GameThreadRenderViews)
		{
			view.DrawData = SRenderViewDrawData();
			view.RenderResourceRegistry = GameThreadResourceRegistry;
			view.RenderGraph.ResourceRegistry = GameThreadResourceRegistry;
			if (!RenderThreadRenderViews->contains(id))
				idsToErase.push_back(id);
		}

		for (const U64& id : idsToErase)
			UnrequestRenderView(id);
	}

	void CRenderManager::RequestRenderView(const U64& renderViewID, std::optional<std::function<void(CRenderTexture)>> callback)
	{
		if (GameThreadRenderViews->contains(renderViewID))
		{
			if (RenderViewCallbacks.contains(renderViewID) && callback.has_value())
			{
				RenderViewCallbacks.at(renderViewID) = callback.value();
			}
			return;
		}

		// TODO.NW: Add size/dimensions to requests
		// TODO.NW: Find a way to keep just one registry for a View and RenderGraph within it
		GameThreadRenderViews->emplace(renderViewID, SRenderView(&RenderStateManager, GEngine::GetAssetRegistry(), GameThreadResourceRegistry));
		// NW: A move constructor was attempted here, but I gave up as it seemed too volatile to move render textures around (from being constructed inline in the emplace
		// to then be moved into the map).
		SRenderView& view = GameThreadRenderViews->at(renderViewID);
		view.RenderViewID = renderViewID;
		view.ViewSize = CurrentWindowResolution;
		const std::string textureNameBase = std::string("_") + std::to_string(view.ViewSize.X) + "x" + std::to_string(view.ViewSize.Y);
		view.RenderGraph.ResourceRegistry = GameThreadResourceRegistry;
		view.RenderTarget = RenderTextureFactory.CreateTexture(std::string(std::string("RT_") + std::string("MRT") + textureNameBase + std::string("_") + std::to_string(view.RenderViewID)).c_str(), view.ViewSize, DXGI_FORMAT_R16G16B16A16_FLOAT);
		view.EditorDataTexture = RenderTextureFactory.CreateTexture(std::string(std::string("RT_") + std::string("EditorData") + textureNameBase + std::string("_") + std::to_string(view.RenderViewID)).c_str(), view.ViewSize, DXGI_FORMAT_R32G32_UINT, true);
		// TODO.NW: Try 16bit for world position? At the very least we should only need xyz, 
		// might also be able to reduce to XY in gbuffer and render to data texture by getting z from the depth texture?
		view.WorldPositionTexture = RenderTextureFactory.CreateTexture(std::string(std::string("RT_") + std::string("WorldPosData") + textureNameBase + std::string("_") + std::to_string(view.RenderViewID)).c_str(), view.ViewSize, DXGI_FORMAT_R32G32B32A32_FLOAT, true);

		if (callback.has_value())
		{
			if (RenderViewCallbacks.contains(renderViewID))
				RenderViewCallbacks.at(renderViewID) = callback.value();
			else
				RenderViewCallbacks.emplace(renderViewID, callback.value());
		}
	}

	void CRenderManager::UnrequestRenderView(const U64& renderViewID, std::map<U64, SRenderView>* collection, CRenderResourceRegistry* registry)
	{
		if (!collection->contains(renderViewID))
			return;

		registry->Deallocate(renderViewID);
		collection->erase(renderViewID);
		
		if (RenderViewCallbacks.contains(renderViewID))
			RenderViewCallbacks.erase(renderViewID);
	}

	void CRenderManager::UnrequestRenderView(const U64& renderViewID)
	{
		UnrequestRenderView(renderViewID, GameThreadRenderViews, GameThreadResourceRegistry);
	}

	const SVector2<U16>& CRenderManager::GetCurrentWindowResolution() const
	{
		return CurrentWindowResolution;
	}

	const SVector2<F32>& CRenderManager::GetShadowAtlasResolution() const
	{
		return ShadowAtlasResolution;
	}

	F32 CRenderManager::GetShadowTestTolerance() const
	{
		return ShadowTestTolerance;
	}

	U32 CRenderManager::GetNumberOfRenderViews() const
	{
		return STATIC_U32(GameThreadRenderViews->size());
	}

	void CRenderManager::SetRenderViewMode(const ERenderViewMode renderPass)
	{
		CurrentRenderViewMode = renderPass;
	}

	ERenderViewMode CRenderManager::GetRenderViewMode() const
	{
		return CurrentRenderViewMode;
	}

	void CRenderManager::DebugLiveRenderObjects() const
	{
		RHI->DebugLiveObjects();
	}

	void CRenderManager::SetRenderDebugParams(SRenderView* renderView, CRenderResourceRegistry& registry, SFinalizePassData& passData)
	{
		switch (CurrentRenderViewMode)
		{
		case ERenderViewMode::Depth:
		{
			renderView->RenderGraph.AddDependency<SGeometryDepthCopyPassData, SFinalizePassData>();
			passData.PrimaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Depth Copy", ERenderResourceFormat::R32_Float, renderView));
			break;
		}
		case ERenderViewMode::GBufferAlbedo:
		{
			renderView->RenderGraph.AddDependency<SGeometryDecalPassData, SFinalizePassData>();
			passData.PrimaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("GBuffer Albedo", ERenderResourceFormat::R8G8B8A8_UnsignedNormalizedInt, renderView));
			break;
		}
		case ERenderViewMode::GBufferNormals:
		{
			renderView->RenderGraph.AddDependency<SGeometryDecalPassData, SFinalizePassData>();
			passData.PrimaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("GBuffer World Normal", ERenderResourceFormat::R16G16B16A16_SignedNormalizedInt, renderView));
			break;
		}
		case ERenderViewMode::GBufferMaterials:
		{
			renderView->RenderGraph.AddDependency<SGeometryDecalPassData, SFinalizePassData>();
			passData.PrimaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("GBuffer Material", ERenderResourceFormat::R8G8B8A8_UnsignedNormalizedInt, renderView));
			break;
		}
		case ERenderViewMode::SSAO:
		{
			renderView->RenderGraph.AddDependency<SSSAOPassData, SFinalizePassData>();
			passData.PrimaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("SSAO Blur Texture", ERenderResourceFormat::R16G16B16A16_Float, renderView));
			break;
		}
		case ERenderViewMode::DeferredLighting:
		{
			renderView->RenderGraph.AddDependency<SLightPassData, SFinalizePassData>();
			passData.PrimaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Lit Scene", ERenderResourceFormat::R16G16B16A16_Float, renderView));
			break;
		}
		case ERenderViewMode::VolumetricLighting:
		{
			// TODO.NW: Note that we're not storing the blurred accumulation in a separate render target anymore, which means we can't both depend on the blur pass and render to the right target.
			// Figure out the nicest method here, currently the accumulation will just not be blurred, despite relying on the blur pass.
			renderView->RenderGraph.AddDependency<SVolumetricBlurPassData, SFinalizePassData>();
			passData.PrimaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Volumetric Accumulation", ERenderResourceFormat::R16G16B16A16_Float, renderView, ERenderTextureSizeHint::HalfResolution));
			break;
		}
		case ERenderViewMode::Bloom:
		{
			renderView->RenderGraph.AddDependency<SBloomPassData, SFinalizePassData>();
			passData.PrimaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Bloom Buffer", ERenderResourceFormat::R16G16B16A16_Float, renderView));
			passData.SecondaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Render Target Copy", ERenderResourceFormat::R16G16B16A16_Float, renderView));
			break;
		}
		case ERenderViewMode::Tonemapping:
		{
			renderView->RenderGraph.AddDependency<STonemappingPassData, SFinalizePassData>();
			passData.PrimaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Tonemapped Texture", ERenderResourceFormat::R16G16B16A16_Float, renderView));
			break;
		}
		case ERenderViewMode::Antialiasing:
		{
			renderView->RenderGraph.AddDependency<SAntialiasingPassData, SFinalizePassData>();
			passData.PrimaryOptionalTextureHandle = passData.AddOutput(registry.DeclareRenderTexture("Antialiased Target", ERenderResourceFormat::R16G16B16A16_Float, renderView));
			passData.SecondaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("Tonemapped Texture", ERenderResourceFormat::R16G16B16A16_Float, renderView));
			break;
		}
		case ERenderViewMode::EditorData:
		{
			renderView->RenderGraph.AddDependency<SEditorWidgetPassData, SFinalizePassData>();
			passData.PrimaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("GBuffer Editor Data", ERenderResourceFormat::R32G32_UnsignedInt, renderView));
			break;
		}
		case ERenderViewMode::WorldPosition:
		{
			renderView->RenderGraph.AddDependency<SEditorWidgetPassData, SFinalizePassData>();
			passData.PrimaryOptionalTextureHandle = passData.AddInput(registry.DeclareRenderTexture("GBuffer World Position", ERenderResourceFormat::R32G32B32A32_Float, renderView));
			break;
		}
		}

		passData.MainRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture(&renderView->RenderTarget, renderView->RenderViewID));
	}

	void CRenderManager::RunRenderDebug(CRenderResourceRegistry& registry, const SFinalizePassData& passData)
	{
		SFullscreenRenderData rendererData;
		rendererData.RenderTarget = registry.GetResource(passData.MainRenderTargetHandle);
		
		if (rendererData.RenderTarget == nullptr)
			return;

		// TODO.NW: Make sure that there's no overlap between editor data textures being bound (specifically the UINT32 one) and other shaders being executed,
		// once the resource registry access has been centralized to the render thread.

		rendererData.TextureResource1 = registry.GetResource(passData.PrimaryOptionalTextureHandle);
		rendererData.PixelShader = EPixelShaders::FullscreenCopy;
		rendererData.BlendState = EBlendStates::Disable;

		switch (CurrentRenderViewMode)
		{
		case ERenderViewMode::Depth:
		{
			rendererData.PixelShader = EPixelShaders::FullscreenCopyDepth;
			break;
		}
		case ERenderViewMode::EditorData:
		{
			rendererData.PixelShader = EPixelShaders::FullscreenEditorData;
			break;
		}
		case ERenderViewMode::WorldPosition:
		{
			rendererData.PixelShader = EPixelShaders::FullscreenWorldPosition;
			break;
		}
		case ERenderViewMode::Bloom: [[fallthrough]];
		case ERenderViewMode::Antialiasing:
		{
			rendererData.TextureResource2 = registry.GetResource(passData.SecondaryOptionalTextureHandle);
			rendererData.PixelShader = EPixelShaders::FullscreenDifference;
			break;
		}
		case ERenderViewMode::GBufferAlbedo: [[fallthrough]];
		case ERenderViewMode::GBufferNormals: [[fallthrough]];
		case ERenderViewMode::GBufferMaterials: [[fallthrough]];
		case ERenderViewMode::SSAO: [[fallthrough]];
		case ERenderViewMode::DeferredLighting: [[fallthrough]];
		case ERenderViewMode::VolumetricLighting: [[fallthrough]];
		case ERenderViewMode::Tonemapping:
		{
			break;
		}
		}

		FullscreenRenderer.Render(rendererData);
	}

	void CRenderManager::CycleRenderViewMode(const SInputActionPayload payload)
	{
		if (!payload.IsPressed)
			return;

		U8 currentViewModeIndex = STATIC_U8(CurrentRenderViewMode);
		switch (payload.Event)
		{
		case EInputActionEvent::CycleRenderViewModeForward:
			currentViewModeIndex = (currentViewModeIndex + 1) % STATIC_U8(ERenderViewMode::Count);
			break;

		case EInputActionEvent::CycleRenderViewModeBackward:
		{
			U8 maxIndex = STATIC_U8(ERenderViewMode::Count) - 1;
			currentViewModeIndex = UMath::Min(--currentViewModeIndex, maxIndex);
		}
			break;

		case EInputActionEvent::CycleRenderViewModeReset:
			currentViewModeIndex = STATIC_U8(ERenderViewMode::All);
			break;

		default:
			break;
		}

		// TODO.NR: Add debug print on screen indicating what render pass is shown
		CurrentRenderViewMode = static_cast<ERenderViewMode>(currentViewModeIndex);
	}

	SRenderView::SRenderView(CRenderStateManager* stateManager, CAssetRegistry* assetRegistry, CRenderResourceRegistry* renderResourceRegistry)
		: StateManager(stateManager)
		, AssetRegistry(assetRegistry)
		, RenderResourceRegistry(renderResourceRegistry)
	{
	}

	SRenderView::~SRenderView()
	{
		ReleaseViewResources();
	}

	void SRenderView::ReleaseViewResources()
	{
		RenderTarget.Release();
		EditorDataTexture.Release();
		WorldPositionTexture.Release();
	}

	SMeshDrawData SRenderView::ConstructMeshDrawData(const SDrawCallData& assetDrawCallData, std::vector<SGraphicsMaterialAsset*>& materialAssets, const U32 renderViewID)
	{
		SMeshDrawData meshDrawData;
		meshDrawData.PrimitiveData.VertexBufferHandle = RenderResourceRegistry->DeclareVertexBuffer<SStaticMeshVertex>(&StateManager->VertexBuffers[assetDrawCallData.VertexBufferIndex], RenderViewID);
		meshDrawData.PrimitiveData.IndexBufferHandle = RenderResourceRegistry->DeclareIndexBuffer(&StateManager->IndexBuffers[assetDrawCallData.IndexBufferIndex], RenderViewID);
		meshDrawData.PrimitiveData.IndexCount = assetDrawCallData.IndexCount;

		SGraphicsMaterialAsset* materialAsset = materialAssets[assetDrawCallData.MaterialIndex];
		std::map<U32, CStaticRenderTexture*> mappedTextures = materialAsset->Material.GetRenderTexturePointers(renderViewID); // TODO.NW: Keep a close eye on this requesting here
		std::map<U32, F32> textureUIDToRuntimeIndex;
		for (auto& [uid, texture] : mappedTextures)
		{
			textureUIDToRuntimeIndex.emplace(uid, STATIC_F32(meshDrawData.MaterialTextureHandles.size()));
			meshDrawData.MaterialTextureHandles.emplace_back(RenderResourceRegistry->DeclareRenderTexture(texture, RenderViewID));
		}

		meshDrawData.MaterialBufferData = SMaterialBufferData(materialAsset->Material);
		for (SRuntimeGraphicsMaterialProperty& property : meshDrawData.MaterialBufferData.Properties)
		{
			if (property.TextureChannelIndex > -1.0f)
				property.TextureIndex = textureUIDToRuntimeIndex.at(property.TextureUID);
		}

		return meshDrawData;
	}

	void SRenderView::AddStaticMeshDrawData(const U32 renderViewID, const U32 meshAssetID, const std::vector<U32>& materialAssetIDs, const std::vector<SMatrix>& transforms, const std::vector<SEntity>& entities, const bool deferCommand)
	{
		U32 drawID = meshAssetID + std::ranges::fold_left(materialAssetIDs, 0, std::plus<U32>());
		 if (deferCommand)
			 drawID += 1000;

		if (!DrawData.StaticMeshDrawData.contains(drawID))
			DrawData.StaticMeshDrawData.emplace(drawID, SStaticMeshDrawData{});

		SStaticMeshDrawData& meshData = DrawData.StaticMeshDrawData.at(drawID);

		meshData.Transforms = transforms;
		meshData.Entities = entities;

		// TODO.NW: Make sure render view unrequests asset data if we do it like this. Maybe in execute?

		// This might be a mistake, took lengths to keep all asset requests on the game thread before. Have to see if this is reasonable
		SStaticMeshAsset* asset = AssetRegistry->RequestAssetData<SStaticMeshAsset>(meshAssetID, renderViewID);
		std::vector<SGraphicsMaterialAsset*> materialAssets = AssetRegistry->RequestAssetData<SGraphicsMaterialAsset>(materialAssetIDs, renderViewID);

		meshData.DrawData.clear(); // Might clear this in Execute and unregister there
		meshData.DrawData.resize(asset->DrawCallData.size());

		for (U64 index = 0; index < asset->DrawCallData.size(); index++)
			meshData.DrawData[index] = ConstructMeshDrawData(asset->DrawCallData[index], materialAssets, renderViewID);
	}

	void SRenderView::AddSkeletalMeshDrawData(const U32 renderViewID, const U32 meshAssetID, const std::vector<U32>& materialAssetIDs, const std::vector<SMatrix>& transforms, const std::vector<SEntity>& entities, const std::vector<SMatrix>& bones, const bool deferCommand)
	{
		U32 drawID = meshAssetID + std::ranges::fold_left(materialAssetIDs, 0, std::plus<U32>());
		if (deferCommand)
			drawID += 1000;

		if (!DrawData.SkeletalMeshDrawData.contains(drawID))
			DrawData.SkeletalMeshDrawData.emplace(drawID, SSkeletalMeshDrawData{});

		SSkeletalMeshDrawData& meshData = DrawData.SkeletalMeshDrawData.at(drawID);

		meshData.Transforms = transforms;
		meshData.Entities = entities;
		meshData.Bones = bones;

		SSkeletalMeshAsset* asset = AssetRegistry->RequestAssetData<SSkeletalMeshAsset>(meshAssetID, renderViewID);
		std::vector<SGraphicsMaterialAsset*> materialAssets = AssetRegistry->RequestAssetData<SGraphicsMaterialAsset>(materialAssetIDs, renderViewID);

		meshData.DrawData.clear(); // Might clear this in Execute and unregister there
		meshData.DrawData.resize(asset->DrawCallData.size());

		for (U64 index = 0; index < asset->DrawCallData.size(); index++)
			meshData.DrawData[index] = ConstructMeshDrawData(asset->DrawCallData[index], materialAssets, renderViewID);
	}

	void SRenderView::ExtractEditorData()
	{
		const U32 size = (ViewSize.X * ViewSize.Y);
		
		const SRenderResourceHandle editorDataTextureHandle = RenderResourceRegistry->DeclareRenderTexture("GBuffer Editor Data", ERenderResourceFormat::R32G32_UnsignedInt, this);
		const SRenderResource* editorDataRenderResource = RenderResourceRegistry->GetResource(editorDataTextureHandle);
		if (editorDataRenderResource == nullptr || !editorDataRenderResource->Description.IsAllocated)
			return;

		void* editorData = EditorDataTexture.MapToCPUFromGPUTexture(editorDataRenderResource->RenderTexture->GetTexture());
		if (editorData != nullptr)
		{
			EntityPerPixelData = std::move(editorData);
			EntityPerPixelDataSize = size;
		}
		EditorDataTexture.UnmapFromCPU();

		const SRenderResourceHandle worldPositionTextureHandle = RenderResourceRegistry->DeclareRenderTexture("GBuffer World Position", ERenderResourceFormat::R32G32B32A32_Float, this);
		const SRenderResource* worldPositionRenderResource = RenderResourceRegistry->GetResource(worldPositionTextureHandle);
		if (worldPositionRenderResource == nullptr || !worldPositionRenderResource->Description.IsAllocated)
			return;

		void* worldPositionData = WorldPositionTexture.MapToCPUFromGPUTexture(worldPositionRenderResource->RenderTexture->GetTexture());
		if (worldPositionData != nullptr)
		{
			WorldPositionPerPixelData = std::move(worldPositionData);
			WorldPositionPerPixelDataSize = size;
		}
		WorldPositionTexture.UnmapFromCPU();
	}
}
