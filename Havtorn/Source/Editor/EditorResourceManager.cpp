// Copyright 2022 Team Havtorn. All Rights Reserved.

#include "EditorResourceManager.h"
#include "EditorManager.h"

#include <Graphics/DefaultRenderPassData.h>
#include <Graphics/GraphicsUtilities.h>
#include <Graphics/GeometryPrimitives.h>
#include <Graphics/RenderManager.h>
#include <Assets/AssetRegistry.h>
#include <MathTypes/MathUtilities.h>

#include <ECS/Systems/AnimatorGraphSystem.h>
#include <ECS/Systems/RenderSystem.h>

namespace Havtorn
{
	intptr_t CEditorResourceManager::GetStaticEditorTextureResource(const EEditorTexture texture) const
	{
		U64 index = static_cast<I64>(texture);

		if (index >= Textures.size())
			return Textures[STATIC_U64(EEditorTexture::None)].GetResource();

		return Textures[index].GetResource();
	}

	void CEditorResourceManager::RequestThumbnailRender(SEditorAssetRepresentation* assetRep, const std::string& filePath) const
	{
		const U32 assetID = SAssetReference(assetRep->Name).UID;
		// TODO.NW: Set up ownership using smart pointers, use weak ptr to capture 'this' here. 
		auto replaceTexture = [this, filePath](CRenderTexture finishedCopy)
		{
			Manager->GetAssetRepFromDirEntry(std::filesystem::directory_entry(filePath))->TextureRef = std::move(finishedCopy);
		};
		RenderManager->RequestRenderView(assetID, replaceTexture);
		
		SRenderView* renderView = RenderManager->GetRenderView(assetID);

		switch (assetRep->AssetType)
		{
		case EAssetType::StaticMesh:
		{
			SStaticMeshAsset* meshAsset = GEngine::GetAssetRegistry()->RequestAssetData<SStaticMeshAsset>(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);
			const F32 aspectRatio = 1.0f;
			const F32 marginPercentage = 1.5f;
			const SVector2<F32> fov = { aspectRatio * 70.0f, 70.0f };

			STransform cameraTransform;
			cameraTransform.Orbit(SVector4(), SMatrix::CreateRotationFromEuler(30.0f, 30.0f, 0.0f));
			cameraTransform.Translate(SVector(meshAsset->BoundsCenter.X, meshAsset->BoundsCenter.Y, -UMathUtilities::GetFocusDistanceForBounds(meshAsset->BoundsCenter, SVector::GetAbsMaxKeepValue(meshAsset->BoundsMax, meshAsset->BoundsMin), fov, marginPercentage)));
			const SMatrix camView = cameraTransform.GetMatrix();
			const SMatrix camProjection = SMatrix::PerspectiveFovLH(UMath::DegToRad(fov.Y), aspectRatio, 0.001f, 100.0f);

			renderView->ViewMatrix = camView;
			renderView->ProjectionMatrix = camProjection;

			for (const SDrawCallData& data : meshAsset->DrawCallData)
			{
				SPrimitiveData primitiveData;
				primitiveData.VertexBufferHandle = renderView->RenderResourceRegistry->DeclareVertexBuffer<SStaticMeshVertex>(&RenderManager->GetRenderStateManager().VertexBuffers[data.VertexBufferIndex], renderView->RenderViewID);
				primitiveData.IndexBufferHandle = renderView->RenderResourceRegistry->DeclareIndexBuffer(&RenderManager->GetRenderStateManager().IndexBuffers[data.IndexBufferIndex], renderView->RenderViewID);
				primitiveData.IndexCount = data.IndexCount;

				SMeshDrawData meshDrawData;
				meshDrawData.PrimitiveData = primitiveData;

				if (!renderView->DrawData.StaticMeshDrawData.contains(assetID))
					renderView->DrawData.StaticMeshDrawData.emplace(assetID, SStaticMeshDrawData{ .Transforms = { SMatrix::Identity }, .Entities = {SEntity::Null} });

				SStaticMeshDrawData& staticMeshDrawData = renderView->DrawData.StaticMeshDrawData.at(assetID);
				staticMeshDrawData.DrawData.push_back(meshDrawData);
			}

			struct SStaticMeshThumbnailPassData : public SRenderPassParams
			{
				SRenderResourceHandle ViewDataBufferHandle;
				SRenderResourceHandle ObjectBufferHandle;
				SRenderResourceHandle MainRenderTargetHandle;
			};
			renderView->RenderGraph.AddPass<SStaticMeshThumbnailPassData>("StaticMeshThumbnail",
				[&](CRenderResourceRegistry& registry)
				{
					SStaticMeshThumbnailPassData passData;

					passData.SetIsRootPass();

					passData.ViewDataBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SFrameBufferData>("View Data Buffer", renderView->RenderViewID));
					passData.ObjectBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SMatrix>("Object Data Buffer", renderView->RenderViewID));
					
					passData.MainRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture(&renderView->RenderTarget, renderView->RenderViewID));

					return passData;
				},
				[=](const SStaticMeshThumbnailPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& renderView)
				{
					SStaticMeshThumbnailRenderData rendererData;

					SFrameBufferData frameBufferData;
					frameBufferData.ToWorldFromCamera = renderView.ViewMatrix;
					frameBufferData.ToCameraFromWorld = renderView.ViewMatrix.FastInverse();
					frameBufferData.ToProjectionFromCamera = renderView.ProjectionMatrix;
					frameBufferData.ToCameraFromProjection = renderView.ProjectionMatrix.Inverse();
					frameBufferData.CameraPosition = renderView.ViewMatrix.GetTranslation4();

					rendererData.ViewDataBuffer = registry.GetResource(data.ViewDataBufferHandle);
					rendererData.ViewDataBuffer->DataBuffer->BindBuffer(frameBufferData);

					SObjectBufferData objectBufferData;
					objectBufferData.ToWorld = SMatrix::Identity;

					rendererData.ObjectBuffer = registry.GetResource(data.ObjectBufferHandle);
					rendererData.ObjectBuffer->DataBuffer->BindBuffer(objectBufferData);

					SMainTargetRenderData targetRenderData;
					targetRenderData.MainRenderTarget = registry.GetResource(data.MainRenderTargetHandle);
					
					renderManager->ThumbnailRenderer.SetupRender(targetRenderData);
						
					for (auto& [drawID, meshData] : renderView.DrawData.StaticMeshDrawData) // Static Mesh Level
					{
						for (const SMeshDrawData& drawData : meshData.DrawData) // Sub Mesh Level
						{
							rendererData.VertexBuffer = registry.GetResource(drawData.PrimitiveData.VertexBufferHandle);
							rendererData.IndexBuffer = registry.GetResource(drawData.PrimitiveData.IndexBufferHandle);
							rendererData.IndexCount = drawData.PrimitiveData.IndexCount;
								
							renderManager->ThumbnailRenderer.RenderStaticMeshThumbnail(rendererData);
						}
					}					
				}
			);

			GEngine::GetAssetRegistry()->UnrequestAsset(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);
		}
			break;
		case EAssetType::SkeletalMesh:
		{
			SSkeletalMeshAsset* meshAsset = GEngine::GetAssetRegistry()->RequestAssetData<SSkeletalMeshAsset>(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);
			const F32 aspectRatio = 1.0f;
			const F32 marginPercentage = 1.5f;
			const SVector2<F32> fov = { aspectRatio * 70.0f, 70.0f };

			STransform cameraTransform;
			cameraTransform.Orbit(SVector4(), SMatrix::CreateRotationFromEuler(30.0f, 30.0f, 0.0f));
			cameraTransform.Translate(SVector(meshAsset->BoundsCenter.X, meshAsset->BoundsCenter.Y, -UMathUtilities::GetFocusDistanceForBounds(meshAsset->BoundsCenter, SVector::GetAbsMaxKeepValue(meshAsset->BoundsMax, meshAsset->BoundsMin), fov, marginPercentage)));
			const SMatrix camView = cameraTransform.GetMatrix();
			const SMatrix camProjection = SMatrix::PerspectiveFovLH(UMath::DegToRad(fov.Y), aspectRatio, 0.001f, 100.0f);

			renderView->ViewMatrix = camView;
			renderView->ProjectionMatrix = camProjection;

			for (const SDrawCallData& data : meshAsset->DrawCallData)
			{
				SPrimitiveData primitiveData;
				primitiveData.VertexBufferHandle = renderView->RenderResourceRegistry->DeclareVertexBuffer<SSkeletalMeshVertex>(&RenderManager->GetRenderStateManager().VertexBuffers[data.VertexBufferIndex], renderView->RenderViewID);
				primitiveData.IndexBufferHandle = renderView->RenderResourceRegistry->DeclareIndexBuffer(&RenderManager->GetRenderStateManager().IndexBuffers[data.IndexBufferIndex], renderView->RenderViewID);
				primitiveData.IndexCount = data.IndexCount;

				SMeshDrawData meshDrawData;
				meshDrawData.PrimitiveData = primitiveData;
				
				std::vector<SMatrix> boneTransforms;
				boneTransforms.resize(meshAsset->BindPoseBones.size(), SMatrix::Identity);
				
				if (!renderView->DrawData.SkeletalMeshDrawData.contains(assetID))
					renderView->DrawData.SkeletalMeshDrawData.emplace(assetID, SSkeletalMeshDrawData{ .Transforms = { SMatrix::Identity }, .Entities = { SEntity::Null }, .Bones = boneTransforms });

				SSkeletalMeshDrawData& skeletalMeshDrawData = renderView->DrawData.SkeletalMeshDrawData.at(assetID);
				skeletalMeshDrawData.DrawData.push_back(meshDrawData);
			}

			struct SSkeletalMeshThumbnailPassData : public SRenderPassParams
			{
				SRenderResourceHandle ViewDataBufferHandle;
				SRenderResourceHandle ObjectBufferHandle;
				SRenderResourceHandle TransformBufferHandle;
				SRenderResourceHandle BoneBufferHandle;
				SRenderResourceHandle MainRenderTargetHandle;
			};
			renderView->RenderGraph.AddPass<SSkeletalMeshThumbnailPassData>("SkeletalMeshThumbnail",
				[&](CRenderResourceRegistry& registry)
				{
					SSkeletalMeshThumbnailPassData passData;

					passData.SetIsRootPass();

					passData.ViewDataBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SFrameBufferData>("View Data Buffer", renderView->RenderViewID));
					passData.ObjectBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SMatrix>("Object Data Buffer", renderView->RenderViewID));
					passData.TransformBufferHandle = passData.AddInput(registry.DeclareVertexBuffer<SMatrix>("Instanced Transform Buffer", renderView->RenderViewID, InstancedDrawInstanceLimit));
					passData.BoneBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SBoneBufferData>("Bone Buffer", renderView->RenderViewID));

					passData.MainRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture(&renderView->RenderTarget, renderView->RenderViewID));

					return passData;
				},
				[=](const SSkeletalMeshThumbnailPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& renderView)
				{
					SSkeletalMeshThumbnailRenderData rendererData;

					SFrameBufferData frameBufferData;
					frameBufferData.ToWorldFromCamera = renderView.ViewMatrix;
					frameBufferData.ToCameraFromWorld = renderView.ViewMatrix.FastInverse();
					frameBufferData.ToProjectionFromCamera = renderView.ProjectionMatrix;
					frameBufferData.ToCameraFromProjection = renderView.ProjectionMatrix.Inverse();
					frameBufferData.CameraPosition = renderView.ViewMatrix.GetTranslation4();

					rendererData.ViewDataBuffer = registry.GetResource(data.ViewDataBufferHandle);
					rendererData.ViewDataBuffer->DataBuffer->BindBuffer(frameBufferData);

					SObjectBufferData objectBufferData;
					objectBufferData.ToWorld = SMatrix::Identity;

					rendererData.ObjectBuffer = registry.GetResource(data.ObjectBufferHandle);
					rendererData.ObjectBuffer->DataBuffer->BindBuffer(objectBufferData);

					SMainTargetRenderData targetRenderData;
					targetRenderData.MainRenderTarget = registry.GetResource(data.MainRenderTargetHandle);

					rendererData.TransformBuffer = registry.GetResource(data.TransformBufferHandle);
					rendererData.BoneBuffer = registry.GetResource(data.BoneBufferHandle);

					renderManager->ThumbnailRenderer.SetupRender(targetRenderData);

					for (auto& [drawID, meshData] : renderView.DrawData.SkeletalMeshDrawData) // Skeletal Mesh Level
					{
						rendererData.TransformBuffer->DataBuffer->BindBuffer(meshData.Transforms);
						rendererData.BoneBuffer->DataBuffer->BindBuffer(meshData.Bones);

						for (const SMeshDrawData& drawData : meshData.DrawData) // Sub Mesh Level
						{
							rendererData.VertexBuffer = registry.GetResource(drawData.PrimitiveData.VertexBufferHandle);
							rendererData.IndexBuffer = registry.GetResource(drawData.PrimitiveData.IndexBufferHandle);
							rendererData.IndexCount = drawData.PrimitiveData.IndexCount;

							renderManager->ThumbnailRenderer.RenderSkeletalMeshThumbnail(rendererData);
						}
					}
				}
			);

			GEngine::GetAssetRegistry()->UnrequestAsset(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);
		}
			break;
		case EAssetType::Material:
		{
			// TODO.NW: Make a utility function to share this functionality with the material tool
			CAssetRegistry* assetRegistry = GEngine::GetAssetRegistry();
			SAssetReference defaultSkyboxRef = SAssetReference("Resources/DefaultSkybox.hva");
			STextureCubeAsset* skybox = assetRegistry->RequestAssetData<STextureCubeAsset>(defaultSkyboxRef, CAssetRegistry::EditorManagerRequestID);
			if (skybox == nullptr || skybox->RenderTexture.GetShaderResourceView() == nullptr)
			{
				HV_LOG_ERROR("No Default Skylight found for rendering material asset thumbnails");
				assetRegistry->UnrequestAsset(defaultSkyboxRef, CAssetRegistry::EditorManagerRequestID);
				return;
			}

			const F32 radius = 2.0f;
			const SVector location = SVector(0.0f, 0.0f, radius);
			const SMatrix camView = SMatrix::LookAtLH(location, SVector(), SVector::Up).FastInverse();
			const SMatrix camProjection = SMatrix::PerspectiveFovLH(UMath::DegToRad(70.0f), 1.0f, 0.01f, 10.0f);

			renderView->ViewMatrix = camView;
			renderView->ProjectionMatrix = camProjection;
			renderView->SkyboxCubemapTextureHandle = renderView->RenderResourceRegistry->DeclareRenderTexture(&skybox->RenderTexture, renderView->RenderViewID);

			SGraphicsMaterialAsset* asset = assetRegistry->RequestAssetData<SGraphicsMaterialAsset>(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);
			CRenderSystem* renderSystem = GEngine::GetWorld()->GetSystem<CRenderSystem>();

			{
				SDrawCallData data;
				data.IndexCount = STATIC_U32(GeometryPrimitives::Icosphere.Indices.size());
				data.VertexBufferIndex = STATIC_U8(EVertexBufferPrimitives::Icosphere);
				data.IndexBufferIndex = STATIC_U8(EIndexBufferPrimitives::Icosphere);
				data.MaterialIndex = 0;

				const SMatrix objectMatrix = SMatrix::CreateRotationFromEuler(SVector(-25.0f, 30.0f, 0.0f)).FastInverse();

				if (SStaticMeshDrawData* drawData = renderSystem->ProcessStaticGeometry(renderView, { data }, { asset },
					SSceneLightCollection{}, false, SSphere(), SFrustum(SMatrix::Identity, SMatrix::Identity), objectMatrix, STATIC_U32(EVertexBufferPrimitives::Icosphere), STATIC_U32(EVertexBufferPrimitives::Icosphere), CAssetRegistry::EditorManagerRequestID))
				{
					drawData->Transforms.push_back(objectMatrix);
					drawData->Entities.push_back(SEntity::Null);
				}
			}

			{
				const SVector4 directionalLightDirection = { 1.0f, 0.0f, 1.0f, 0.0f };
				const SVector4 directionalLightColor = { SColor::White.AsVector(), 0.25f };

				SShadowmapViewData shadowmapView;
				shadowmapView.ShadowProjectionMatrix = SMatrix::OrthographicLH(8.0f, 8.0f, -8.0f, 8.0f);

				const SVector2<F32> shadowAtlasResolution = RenderManager->GetShadowAtlasResolution();
				const F32 shadowTestTolerance = RenderManager->GetShadowTestTolerance();
				const auto& [bufferData, viewportIndices] = renderSystem->ProcessShadowmapBufferData({ shadowmapView }, shadowAtlasResolution, shadowTestTolerance);

				renderView->DrawData.DirectionalLightDrawData.emplace_back(SDirectionalLightDrawData
					{
						// Filled by mesh processing
						.ShadowCasterData = {},
						.LightBufferData = { .ToDirectionalLight = directionalLightDirection, .DirectionalLightColor = directionalLightColor },
						.ShadowmapBufferData = bufferData[0],
						.VolumetricBufferData = {},
						.CubemapTextureHandle = renderView->SkyboxCubemapTextureHandle,
						.ShadowmapViewportIndex = viewportIndices[0],
						.RenderVolumetrics = false
					});
			}

			RenderManager->AddDefaultPasses(renderView, false);
			assetRegistry->UnrequestAsset(defaultSkyboxRef, CAssetRegistry::EditorManagerRequestID);
			assetRegistry->UnrequestAsset(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);
		}
			break;
		case EAssetType::SkeletalAnimation:
		{
			// TODO.NW: Add utility function to render skeletal mesh, skeletal animation, and animated skeletal animation thumbnails
			SSkeletalAnimationAsset* animationAsset = GEngine::GetAssetRegistry()->RequestAssetData<SSkeletalAnimationAsset>(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);
			SSkeletalMeshAsset* meshAsset = GEngine::GetAssetRegistry()->RequestAssetData<SSkeletalMeshAsset>(SAssetReference(animationAsset->RigPath), CAssetRegistry::EditorManagerRequestID);
			const F32 aspectRatio = 1.0f;
			const F32 marginPercentage = 1.5f;
			const SVector2<F32> fov = { aspectRatio * 70.0f, 70.0f };

			STransform cameraTransform;
			cameraTransform.Orbit(SVector4(), SMatrix::CreateRotationFromEuler(30.0f, 30.0f, 0.0f));
			cameraTransform.Translate(SVector(meshAsset->BoundsCenter.X, meshAsset->BoundsCenter.Y, -UMathUtilities::GetFocusDistanceForBounds(meshAsset->BoundsCenter, SVector::GetAbsMaxKeepValue(meshAsset->BoundsMax, meshAsset->BoundsMin), fov, marginPercentage)));
			const SMatrix camView = cameraTransform.GetMatrix();
			const SMatrix camProjection = SMatrix::PerspectiveFovLH(UMath::DegToRad(fov.Y), aspectRatio, 0.001f, 100.0f);

			renderView->ViewMatrix = camView;
			renderView->ProjectionMatrix = camProjection;

			const std::vector<SMatrix> boneTransforms = GEngine::GetWorld()->GetSystem<CAnimatorGraphSystem>()->ReadAssetAnimationPose(filePath, 0.0f);
			for (const SDrawCallData& data : meshAsset->DrawCallData)
			{
				SPrimitiveData primitiveData;
				primitiveData.VertexBufferHandle = renderView->RenderResourceRegistry->DeclareVertexBuffer<SSkeletalMeshVertex>(&RenderManager->GetRenderStateManager().VertexBuffers[data.VertexBufferIndex], renderView->RenderViewID);
				primitiveData.IndexBufferHandle = renderView->RenderResourceRegistry->DeclareIndexBuffer(&RenderManager->GetRenderStateManager().IndexBuffers[data.IndexBufferIndex], renderView->RenderViewID);
				primitiveData.IndexCount = data.IndexCount;

				SMeshDrawData meshDrawData;
				meshDrawData.PrimitiveData = primitiveData;

				if (!renderView->DrawData.SkeletalMeshDrawData.contains(assetID))
					renderView->DrawData.SkeletalMeshDrawData.emplace(assetID, SSkeletalMeshDrawData{ .Transforms = { SMatrix::Identity }, .Entities = { SEntity::Null }, .Bones = boneTransforms });

				SSkeletalMeshDrawData& skeletalMeshDrawData = renderView->DrawData.SkeletalMeshDrawData.at(assetID);
				skeletalMeshDrawData.DrawData.push_back(meshDrawData);
			}

			struct SSkeletalMeshThumbnailPassData : public SRenderPassParams
			{
				SRenderResourceHandle ViewDataBufferHandle;
				SRenderResourceHandle ObjectBufferHandle;
				SRenderResourceHandle TransformBufferHandle;
				SRenderResourceHandle BoneBufferHandle;
				SRenderResourceHandle MainRenderTargetHandle;
			};
			renderView->RenderGraph.AddPass<SSkeletalMeshThumbnailPassData>("SkeletalMeshThumbnail",
				[&](CRenderResourceRegistry& registry)
				{
					SSkeletalMeshThumbnailPassData passData;

					passData.SetIsRootPass();

					passData.ViewDataBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SFrameBufferData>("View Data Buffer", renderView->RenderViewID));
					passData.ObjectBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SMatrix>("Object Data Buffer", renderView->RenderViewID));
					passData.TransformBufferHandle = passData.AddInput(registry.DeclareVertexBuffer<SMatrix>("Instanced Transform Buffer", renderView->RenderViewID, InstancedDrawInstanceLimit));
					passData.BoneBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SBoneBufferData>("Bone Buffer", renderView->RenderViewID));

					passData.MainRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture(&renderView->RenderTarget, renderView->RenderViewID));

					return passData;
				},
				[=](const SSkeletalMeshThumbnailPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& renderView)
				{
					SSkeletalMeshThumbnailRenderData rendererData;

					SFrameBufferData frameBufferData;
					frameBufferData.ToWorldFromCamera = renderView.ViewMatrix;
					frameBufferData.ToCameraFromWorld = renderView.ViewMatrix.FastInverse();
					frameBufferData.ToProjectionFromCamera = renderView.ProjectionMatrix;
					frameBufferData.ToCameraFromProjection = renderView.ProjectionMatrix.Inverse();
					frameBufferData.CameraPosition = renderView.ViewMatrix.GetTranslation4();

					rendererData.ViewDataBuffer = registry.GetResource(data.ViewDataBufferHandle);
					rendererData.ViewDataBuffer->DataBuffer->BindBuffer(frameBufferData);

					SObjectBufferData objectBufferData;
					objectBufferData.ToWorld = SMatrix::Identity;

					rendererData.ObjectBuffer = registry.GetResource(data.ObjectBufferHandle);
					rendererData.ObjectBuffer->DataBuffer->BindBuffer(objectBufferData);

					SMainTargetRenderData targetRenderData;
					targetRenderData.MainRenderTarget = registry.GetResource(data.MainRenderTargetHandle);

					rendererData.TransformBuffer = registry.GetResource(data.TransformBufferHandle);
					rendererData.BoneBuffer = registry.GetResource(data.BoneBufferHandle);

					renderManager->ThumbnailRenderer.SetupRender(targetRenderData);

					for (auto& [drawID, meshData] : renderView.DrawData.SkeletalMeshDrawData) // Skeletal Mesh Level
					{
						rendererData.TransformBuffer->DataBuffer->BindBuffer(meshData.Transforms);
						rendererData.BoneBuffer->DataBuffer->BindBuffer(meshData.Bones);

						for (const SMeshDrawData& drawData : meshData.DrawData) // Sub Mesh Level
						{
							rendererData.VertexBuffer = registry.GetResource(drawData.PrimitiveData.VertexBufferHandle);
							rendererData.IndexBuffer = registry.GetResource(drawData.PrimitiveData.IndexBufferHandle);
							rendererData.IndexCount = drawData.PrimitiveData.IndexCount;

							renderManager->ThumbnailRenderer.RenderSkeletalMeshThumbnail(rendererData);
						}
					}
				}
			);

			// TODO.NW: Figure out how this asset requesting should happen
			//GEngine::GetAssetRegistry()->UnrequestAsset(SAssetReference(animationAsset->RigPath), CAssetRegistry::EditorManagerRequestID);
			GEngine::GetAssetRegistry()->UnrequestAsset(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);
		}
			break;
		case EAssetType::Texture:
		{
			STextureAsset* textureAsset = GEngine::GetAssetRegistry()->RequestAssetData<STextureAsset>(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);

			struct STextureThumbnailPassData : public SRenderPassParams
			{
				SRenderResourceHandle AssetTextureHandle;
				SRenderResourceHandle RenderTargetHandle;
			};
			renderView->RenderGraph.AddPass<STextureThumbnailPassData>("TextureThumbnail",
				[&](CRenderResourceRegistry& registry)
				{
					STextureThumbnailPassData passData;

					passData.SetIsRootPass();

					passData.AssetTextureHandle = passData.AddInput(registry.DeclareRenderTexture(&textureAsset->RenderTexture, renderView->RenderViewID));
					passData.RenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture(&renderView->RenderTarget, renderView->RenderViewID));

					return passData;
				},
				[=](const STextureThumbnailPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& /*renderView*/)
				{
					STextureThumbnailRenderData rendererData;
					rendererData.RenderTarget = registry.GetResource(data.RenderTargetHandle);
					rendererData.TextureResource = registry.GetResource(data.AssetTextureHandle);
					renderManager->ThumbnailRenderer.RenderTextureThumbnail(rendererData);
				}
			);

			GEngine::GetAssetRegistry()->UnrequestAsset(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);
		}
			break;
		case EAssetType::TextureCube:
		{
			STextureCubeAsset* textureAsset = GEngine::GetAssetRegistry()->RequestAssetData<STextureCubeAsset>(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);

			struct STextureCubeThumbnailPassData : public SRenderPassParams
			{
				SRenderResourceHandle AssetTextureHandle;
				SRenderResourceHandle RenderTargetHandle;
			};
			renderView->RenderGraph.AddPass<STextureCubeThumbnailPassData>("TextureCubeThumbnail",
				[&](CRenderResourceRegistry& registry)
				{
					STextureCubeThumbnailPassData passData;

					passData.SetIsRootPass();

					passData.AssetTextureHandle = passData.AddInput(registry.DeclareRenderTexture(&textureAsset->RenderTexture, renderView->RenderViewID));
					passData.RenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture(&renderView->RenderTarget, renderView->RenderViewID));

					return passData;
				},
				[=](const STextureCubeThumbnailPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& /*renderView*/)
				{
					SMainTargetRenderData targetData;
					targetData.MainRenderTarget = registry.GetResource(data.RenderTargetHandle);
					renderManager->ThumbnailRenderer.SetupRender(targetData);

					SCubemapThumbnailRenderData rendererData;
					rendererData.CubemapTexture = registry.GetResource(data.AssetTextureHandle);
					renderManager->ThumbnailRenderer.RenderCubemapTextureThumbnail(rendererData);
				}
			);

			GEngine::GetAssetRegistry()->UnrequestAsset(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);
		}
			break;
		default:
			break;
		}
	}

	void CEditorResourceManager::AnimateAssetTexture(SEditorAssetRepresentation* assetRep, SRenderView* renderView, const std::string& filePath, const F32 animationTime) const
	{
		U32 assetID = SAssetReference(assetRep->Name).UID;

		switch (assetRep->AssetType)
		{
		case EAssetType::SkeletalAnimation:
		{
			SSkeletalAnimationAsset* animationAsset = GEngine::GetAssetRegistry()->RequestAssetData<SSkeletalAnimationAsset>(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);
			SSkeletalMeshAsset* meshAsset = GEngine::GetAssetRegistry()->RequestAssetData<SSkeletalMeshAsset>(SAssetReference(animationAsset->RigPath), CAssetRegistry::EditorManagerRequestID);
			const F32 aspectRatio = 1.0f;
			const F32 marginPercentage = 1.5f;
			const SVector2<F32> fov = { aspectRatio * 70.0f, 70.0f };

			STransform cameraTransform;
			cameraTransform.Orbit(SVector4(), SMatrix::CreateRotationFromEuler(30.0f, 30.0f, 0.0f));
			cameraTransform.Translate(SVector(meshAsset->BoundsCenter.X, meshAsset->BoundsCenter.Y, -UMathUtilities::GetFocusDistanceForBounds(meshAsset->BoundsCenter, SVector::GetAbsMaxKeepValue(meshAsset->BoundsMax, meshAsset->BoundsMin), fov, marginPercentage)));
			const SMatrix camView = cameraTransform.GetMatrix();
			const SMatrix camProjection = SMatrix::PerspectiveFovLH(UMath::DegToRad(fov.Y), aspectRatio, 0.001f, 100.0f);

			renderView->ViewMatrix = camView;
			renderView->ProjectionMatrix = camProjection;

			const std::vector<SMatrix> boneTransforms = GEngine::GetWorld()->GetSystem<CAnimatorGraphSystem>()->ReadAssetAnimationPose(filePath, animationTime);
			for (const SDrawCallData& data : meshAsset->DrawCallData)
			{
				SPrimitiveData primitiveData;
				primitiveData.VertexBufferHandle = renderView->RenderResourceRegistry->DeclareVertexBuffer<SSkeletalMeshVertex>(&RenderManager->GetRenderStateManager().VertexBuffers[data.VertexBufferIndex], renderView->RenderViewID);
				primitiveData.IndexBufferHandle = renderView->RenderResourceRegistry->DeclareIndexBuffer(&RenderManager->GetRenderStateManager().IndexBuffers[data.IndexBufferIndex], renderView->RenderViewID);
				primitiveData.IndexCount = data.IndexCount;

				SMeshDrawData meshDrawData;
				meshDrawData.PrimitiveData = primitiveData;

				if (!renderView->DrawData.SkeletalMeshDrawData.contains(assetID))
					renderView->DrawData.SkeletalMeshDrawData.emplace(assetID, SSkeletalMeshDrawData{ .Transforms = { SMatrix::Identity }, .Entities = { SEntity::Null }, .Bones = boneTransforms });

				SSkeletalMeshDrawData& skeletalMeshDrawData = renderView->DrawData.SkeletalMeshDrawData.at(assetID);
				skeletalMeshDrawData.DrawData.push_back(meshDrawData);
			}

			struct SSkeletalMeshThumbnailPassData : public SRenderPassParams
			{
				SRenderResourceHandle ViewDataBufferHandle;
				SRenderResourceHandle ObjectBufferHandle;
				SRenderResourceHandle TransformBufferHandle;
				SRenderResourceHandle BoneBufferHandle;
				SRenderResourceHandle MainRenderTargetHandle;
			};
			renderView->RenderGraph.AddPass<SSkeletalMeshThumbnailPassData>("SkeletalMeshThumbnail",
				[&](CRenderResourceRegistry& registry)
				{
					SSkeletalMeshThumbnailPassData passData;

					passData.SetIsRootPass();

					passData.ViewDataBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SFrameBufferData>("View Data Buffer", renderView->RenderViewID));
					passData.ObjectBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SMatrix>("Object Data Buffer", renderView->RenderViewID));
					passData.TransformBufferHandle = passData.AddInput(registry.DeclareVertexBuffer<SMatrix>("Instanced Transform Buffer", renderView->RenderViewID, InstancedDrawInstanceLimit));
					passData.BoneBufferHandle = passData.AddInput(registry.DeclareConstantBuffer<SBoneBufferData>("Bone Buffer", renderView->RenderViewID));

					passData.MainRenderTargetHandle = passData.AddOutput(registry.DeclareRenderTexture(&renderView->RenderTarget, renderView->RenderViewID));

					return passData;
				},
				[=](const SSkeletalMeshThumbnailPassData& data, CRenderResourceRegistry& registry, CRenderManager* renderManager, SRenderView& renderView)
				{
					SSkeletalMeshThumbnailRenderData rendererData;

					SFrameBufferData frameBufferData;
					frameBufferData.ToWorldFromCamera = renderView.ViewMatrix;
					frameBufferData.ToCameraFromWorld = renderView.ViewMatrix.FastInverse();
					frameBufferData.ToProjectionFromCamera = renderView.ProjectionMatrix;
					frameBufferData.ToCameraFromProjection = renderView.ProjectionMatrix.Inverse();
					frameBufferData.CameraPosition = renderView.ViewMatrix.GetTranslation4();

					rendererData.ViewDataBuffer = registry.GetResource(data.ViewDataBufferHandle);
					rendererData.ViewDataBuffer->DataBuffer->BindBuffer(frameBufferData);

					SObjectBufferData objectBufferData;
					objectBufferData.ToWorld = SMatrix::Identity;

					rendererData.ObjectBuffer = registry.GetResource(data.ObjectBufferHandle);
					rendererData.ObjectBuffer->DataBuffer->BindBuffer(objectBufferData);

					SMainTargetRenderData targetRenderData;
					targetRenderData.MainRenderTarget = registry.GetResource(data.MainRenderTargetHandle);

					rendererData.TransformBuffer = registry.GetResource(data.TransformBufferHandle);
					rendererData.BoneBuffer = registry.GetResource(data.BoneBufferHandle);

					renderManager->ThumbnailRenderer.SetupRender(targetRenderData);

					for (auto& [drawID, meshData] : renderView.DrawData.SkeletalMeshDrawData) // Skeletal Mesh Level
					{
						rendererData.TransformBuffer->DataBuffer->BindBuffer(meshData.Transforms);
						rendererData.BoneBuffer->DataBuffer->BindBuffer(meshData.Bones);

						for (const SMeshDrawData& drawData : meshData.DrawData) // Sub Mesh Level
						{
							rendererData.VertexBuffer = registry.GetResource(drawData.PrimitiveData.VertexBufferHandle);
							rendererData.IndexBuffer = registry.GetResource(drawData.PrimitiveData.IndexBufferHandle);
							rendererData.IndexCount = drawData.PrimitiveData.IndexCount;

							renderManager->ThumbnailRenderer.RenderSkeletalMeshThumbnail(rendererData);
						}
					}
				}
			);

			// TODO.NW: Figure out how this asset requesting should happen
			//GEngine::GetAssetRegistry()->UnrequestAsset(SAssetReference(animationAsset->RigPath), CAssetRegistry::EditorManagerRequestID);
			GEngine::GetAssetRegistry()->UnrequestAsset(SAssetReference(filePath), CAssetRegistry::EditorManagerRequestID);
			
			break;
		}
		case EAssetType::AudioClip: // TODO.NW: Play sound? Probably want to do that if selected and pressing play instead
			break;
		case EAssetType::SpriteAnimation:
			break;
		case EAssetType::StaticMesh:
		case EAssetType::SkeletalMesh:
		case EAssetType::Texture:
		case EAssetType::TextureCube:
		case EAssetType::Material:
		case EAssetType::Scene:
		case EAssetType::Sequencer:
		case EAssetType::None:
		default:
			break;
		}
	}

	std::string CEditorResourceManager::CreateAsset(const std::string& destinationPath, const SAssetFileHeader& fileHeader) const
	{
		return GEngine::GetAssetRegistry()->CreateNewAsset(destinationPath, fileHeader);
	}

	std::string CEditorResourceManager::ConvertToHVA(const std::string& filePath, const std::string& destinationPath, const SSourceAssetData& sourceAssetData) const
	{
		return GEngine::GetAssetRegistry()->ImportAsset(filePath, destinationPath, sourceAssetData);
	}

	void CEditorResourceManager::CreateMaterial(const std::string& destinationPath, const SMaterialAssetFileHeader& fileHeader) const
	{
		const auto data = new char[fileHeader.GetSize()];
		fileHeader.Serialize(data);
		UFileSystem::Serialize(destinationPath, &data[0], fileHeader.GetSize());
		delete[] data;
	}

	void CEditorResourceManager::CreateMaterial(const std::string& destinationPath, const std::array<std::string, 3>& texturePaths) const
	{
		SMaterialAssetFileHeader asset;

		std::string materialName = UGeneralUtils::ExtractFileBaseNameFromPath(destinationPath);

		asset.Name = "M_" + materialName;
		asset.Material.Properties[0] = { -1.0f, texturePaths[0], 0 };
		asset.Material.Properties[1] = { -1.0f, texturePaths[0], 1 };
		asset.Material.Properties[2] = { -1.0f, texturePaths[0], 2 };
		asset.Material.Properties[3] = { -1.0f, texturePaths[0], 3 };
		asset.Material.Properties[4] = { -1.0f, texturePaths[2], 3 };
		asset.Material.Properties[5] = { -1.0f, texturePaths[2], 1 };
		asset.Material.Properties[6] = { -1.0f, CHavtornStaticString<128>(), -1 };
		asset.Material.Properties[7] = { -1.0f, texturePaths[2], 2 };
		asset.Material.Properties[8] = { -1.0f, texturePaths[1], 0 };
		asset.Material.Properties[9] = { -1.0f, texturePaths[1], 1 };
		asset.Material.Properties[10] = { -1.0f, texturePaths[1], 2 };
		asset.Material.RecreateZ = true;

		CreateMaterial(destinationPath, asset);
	}

	std::string CEditorResourceManager::GetFileName(EEditorTexture texture, const std::string& extension, const std::string& prefix)
	{
		return ResourceAssetPath + prefix + magic_enum::enum_name(texture).data() + extension;
	}

//#define ALBEDO_R            0
//#define ALBEDO_G            1
//#define ALBEDO_B            2
//#define ALBEDO_A            3
//#define NORMAL_X            4
//#define NORMAL_Y            5
//#define NORMAL_Z            6
//#define AMBIENT_OCCLUSION   7
//#define METALNESS           8
//#define ROUGHNESS           9
//#define EMISSIVE            10

	CEditorResourceManager::~CEditorResourceManager()
	{
		for (CStaticRenderTexture& texture : Textures)
			texture.ReleaseTexture();
	}

	bool CEditorResourceManager::Init(CEditorManager* editorManager, CRenderManager* renderManager)
	{
		Manager = editorManager;
		RenderManager = renderManager;
		U64 textureCount = static_cast<U64>(EEditorTexture::Count);
		Textures.resize(textureCount);

		//SMaterialAssetFileHeader previewMaterial;
		//previewMaterial.Name = "M_MeshPreview";
		//previewMaterial.Material.Properties[ALBEDO_R] = { 0.8f, {}, -1 };
		//previewMaterial.Material.Properties[ALBEDO_G] = { 0.8f, {}, -1 };
		//previewMaterial.Material.Properties[ALBEDO_B] = { 0.8f, {}, -1 };
		//previewMaterial.Material.Properties[ALBEDO_A] = { 1.0f, {}, -1 };
		//previewMaterial.Material.Properties[NORMAL_X] = { 0.0f, {}, -1 };
		//previewMaterial.Material.Properties[NORMAL_Y] = { 0.0f, {}, -1 };
		//previewMaterial.Material.Properties[NORMAL_Z] = { 1.0f, {}, -1 };
		//previewMaterial.Material.Properties[AMBIENT_OCCLUSION] = { 0.0f, {}, -1 };
		//previewMaterial.Material.Properties[METALNESS] = { 0.0f, {}, -1 };
		//previewMaterial.Material.Properties[ROUGHNESS] = { 1.0f, {}, -1 };
		//previewMaterial.Material.Properties[EMISSIVE] = { 0.0f, {}, -1 };
		//previewMaterial.Material.RecreateZ = true;

		//CreateMaterial("Resources/" + previewMaterial.Name + ".hva", previewMaterial);

		CAssetRegistry* assetRegistry = GEngine::GetAssetRegistry();
		for (U64 index = 0; index < textureCount; index++)
		{
			const EEditorTexture texture = static_cast<EEditorTexture>(index);
			const std::string assetSubDirectory = "Assets/";
			const std::string assetPath = GetFileName(texture, ".hva", assetSubDirectory);
			if (!UFileSystem::Exists(assetPath))
			{
				const std::string sourcePath = GetFileName(texture, ".dds");
				SSourceAssetData sourceData;
				sourceData.AssetType = EAssetType::Texture;
				sourceData.Version = 1;
				sourceData.SourcePath = sourcePath;
				sourceData.Variant = STextureCubeSourceData{ .OriginalFormat = ETextureFormat::DDS };
				assetRegistry->ImportAsset(sourcePath, ResourceAssetPath + assetSubDirectory, sourceData);
			}

			STextureAsset* assetData = assetRegistry->RequestAssetData<STextureAsset>(SAssetReference(assetPath), CAssetRegistry::EditorManagerRequestID);
			Textures[index] = assetData->RenderTexture;
			assetRegistry->UnrequestAsset(SAssetReference(assetPath), CAssetRegistry::EditorManagerRequestID);
		}

		// Adding None texture at the end
		Textures.emplace_back(CStaticRenderTexture());

		return true;
	}
}
